/**
 * 時間のかかる操作 (ステートフルプロセスチェーン) を画面から始め、終わるまで続きを受け取る。
 *
 * HTTPS で始め、途中なら /auth の WebSocket で続きを受ける。つながっていなければ、2 秒ごとに読み直す
 * (spec/feature/process-chain.md)。この形を持たないサーバーでは、previous (今までの操作) を使う。
 */
import { getAccessToken, getRefreshToken, usesDeviceSession } from "./browser-token-store";
import { refreshBrowserAccessToken } from "./browser-refresh";
import { wsClient } from "./ws-client";

const API_BASE = import.meta.env.VITE_API_BASE ?? "";
const POLL_MS = 2_000;
/** 続きが届かないまま待つ時間。過ぎたら、届け損ねたかどうかを HTTPS で確かめる。 */
const SILENCE_MS = 10_000;
const START_ATTEMPTS = 3;
/** 続けてこの回数読めなければ、待つのをやめる (約 1 分)。 */
const READ_ATTEMPTS = 30;

export interface ChainStep {
  unit: string;
  name: string;
  key?: string;
  status: "accepted" | "running" | "succeeded" | "failed" | "cancelled" | "timed_out" | "skipped";
  result?: Record<string, unknown>;
  error?: { kind: string; retryable: boolean };
}
export interface ChainEnvelope {
  chain: string;
  call: string;
  seq: number;
  chainState: "pending" | "succeeded" | "failed" | "cancelled" | "timed_out";
  data?: unknown;
  trace: ChainStep[];
}

export interface ChainRequest<T> {
  path: string;
  fields: Record<string, unknown>;
  /** この形を持たないサーバーで使う、今までの操作。 */
  previous: () => Promise<T>;
  /** 本人の確認が要る操作の証明を取る。 */
  proof?: () => Promise<string>;
  /** ログイン前の操作か。この画面だけの鍵を作り、続きもその鍵で読む (WebSocket は使わない)。 */
  guest?: boolean;
  /** 失敗の理由 (段の error.kind) ごとの、画面に出す文。 */
  messages?: Record<string, string>;
  /** 段が進むたびに、今までに分かった全部の段を渡す。 */
  onProgress?: (steps: ChainStep[]) => void;
}

const COMMON_MESSAGES: Record<string, string> = {
  refused: "相手のサービスに断られました。時間を置いてやり直してください。",
  unreachable: "相手のサービスにつながりませんでした。時間を置いてやり直してください。",
  "database-failed": "記録を保存できませんでした。時間を置いてやり直してください。",
  "storage-unavailable": "記録を保存できませんでした。時間を置いてやり直してください。",
  interrupted: "サーバーの再起動で途中で止まりました。今の状態を確かめてから、やり直してください。",
  "result-gone": "結果を受け取れませんでした。終わっていることがあります。今の状態を確かめてから、やり直してください。",
  "subject-revoked": "ログインの状態が変わったため止まりました。ログインし直してください。",
};

class ChainRefusal extends Error {
  unsure = false;
  constructor(readonly status: number, readonly code: string, message: string) { super(message); }
}

/** 失敗で終わった。kind は、失敗した段の理由。 */
export class ChainFailure extends Error {
  constructor(readonly kind: string, message: string) { super(message); }
}

type Send = (path: string, init?: RequestInit) => Promise<Response>;

/** ログイン前の画面の送り方。鍵は、この操作の間だけ、この画面が持つ。 */
function guestSend(): Send {
  const bytes = crypto.getRandomValues(new Uint8Array(32));
  const key = btoa(String.fromCharCode(...bytes)).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
  return (path, init = {}) => fetch(`${API_BASE}${path}`, {
    ...init,
    headers: { ...(init.headers as Record<string, string> | undefined), "X-Cernere-Chain-Key": key },
  });
}

async function authorizedFetch(path: string, init: RequestInit = {}): Promise<Response> {
  if (!getAccessToken() && usesDeviceSession()) await refreshBrowserAccessToken();
  const send = () => fetch(`${API_BASE}${path}`, {
    ...init,
    headers: { ...(init.headers as Record<string, string> | undefined), Authorization: `Bearer ${getAccessToken() ?? ""}` },
  });
  const response = await send();
  if (response.status !== 401 || !(getRefreshToken() || usesDeviceSession())) return response;
  return await refreshBrowserAccessToken() ? send() : response;
}

/** 途中の中継が返した失敗か。サーバーの答えではないので、出し直してよい。 */
async function isRelayFailure(response: Response): Promise<boolean> {
  if (![502, 503, 504].includes(response.status)) return false;
  const body = await response.clone().json().catch(() => null) as { error?: { code?: string } } | null;
  return !(body?.error as { code?: string } | undefined)?.code;
}

async function envelopeOf(response: Response): Promise<ChainEnvelope> {
  const body = await response.json().catch(() => null) as ChainEnvelope & { error?: { code?: string; message?: string } } | null;
  if (response.ok && body?.chainState) return body;
  throw new ChainRefusal(response.status, body?.error?.code ?? "", body?.error?.message ?? `HTTP ${response.status}`);
}

let support: Promise<boolean> | null = null;
/** サーバーがこの形を持つか。無いチェーンを読み、チェーンの答え方で断られるかを見る。 */
function chainsSupported(send: Send): Promise<boolean> {
  support ??= send(`/api/chains/${crypto.randomUUID()}/1?afterSeq=0`)
    .then(async (response) => {
      const body = await response.json().catch(() => null) as { error?: { code?: string } } | null;
      return typeof body?.error === "object" && body.error.code === "CHAIN_NOT_FOUND";
    })
    .catch(() => false)
    .then((supported) => {
      if (!supported) support = null; // 一時的な失敗かもしれないので、次の操作でまた確かめる
      return supported;
    });
  return support;
}

/** 始める。応答が届かなかった後に断られたときは、始まっていることがあるので unsure を立てる。 */
async function start<T>(request: ChainRequest<T>, send: Send, chain: string): Promise<ChainEnvelope> {
  const proof = await request.proof?.();
  const body = JSON.stringify({ ...request.fields, ctx: { chain, call: "1", unitLimit: 256 } });
  for (let attempt = 1; ; ++attempt) {
    let response: Response | null = null;
    let lost: unknown;
    try {
      response = await send(request.path, {
        method: "POST",
        headers: { "Content-Type": "application/json", ...(proof ? { "X-Cernere-Action-Proof": proof } : {}) },
        body,
      });
    } catch (error) {
      lost = error;
    }
    if (response && !await isRelayFailure(response)) {
      return envelopeOf(response).catch((error: unknown) => {
        if (error instanceof ChainRefusal && attempt > 1) error.unsure = true;
        throw error;
      });
    }
    // 応答が届かなかった。同じ chain で出し直せば、二重には動かない。
    if (attempt >= START_ATTEMPTS) throw lost ?? new ChainFailure("result-gone", COMMON_MESSAGES["result-gone"]!);
    await sleep(POLL_MS);
  }
}

const sleep = (ms: number) => new Promise<void>((resolve) => { setTimeout(resolve, ms); });

let lastRequestId = 0;
interface ChainMessage { type: string; requestId?: number; envelope?: ChainEnvelope }

/** WebSocket で続きを受ける。つながっていないか、しばらく何も届かなければ false (HTTPS で読み直す)。 */
async function follow(chain: string, afterSeq: number, take: (envelope: ChainEnvelope) => boolean): Promise<boolean> {
  const requestId = ++lastRequestId;
  return new Promise<boolean>((resolve) => {
    let timer: ReturnType<typeof setTimeout> | undefined;
    let leave: () => void = () => {};
    const finish = (done: boolean) => {
      clearTimeout(timer);
      leave();
      resolve(done);
    };
    const wait = () => {
      clearTimeout(timer);
      timer = setTimeout(() => { finish(false); }, SILENCE_MS);
    };
    leave = wsClient.onMessage((raw) => {
      const message = raw as unknown as ChainMessage;
      if (message.requestId !== requestId || !message.type.startsWith("chain.")) return;
      if (!message.envelope) finish(false);
      else if (take(message.envelope)) finish(true);
      else wait();
    });
    wait();
    if (!wsClient.send({ type: "chain.read", requestId, chain, call: "1", afterSeq })) finish(false);
  });
}

/** 失敗した段の理由と、画面に出す文。 */
export function chainFailure(state: ChainEnvelope["chainState"], steps: ChainStep[], messages: Record<string, string> = {}): ChainFailure {
  const kind = steps.find((step) => step.error && step.error.kind !== "child-failed")?.error?.kind ?? state;
  const byState = state === "timed_out" ? "時間内に終わりませんでした。今の状態を確かめてから、やり直してください。"
    : state === "cancelled" ? "取り消しました。"
      : "操作に失敗しました。時間を置いてやり直してください。";
  return new ChainFailure(kind, messages[kind] ?? COMMON_MESSAGES[kind] ?? byState);
}

/** 始めて、終わるまで待つ。成功なら根の data、失敗なら画面に出す文の例外。 */
export async function runChain<T>(request: ChainRequest<T>): Promise<T> {
  const send = request.guest ? guestSend() : authorizedFetch;
  if (!await chainsSupported(send)) return request.previous();
  const chain = crypto.randomUUID();
  const steps = new Map<string, ChainStep>();
  let latest: ChainEnvelope;
  const take = (envelope: ChainEnvelope): boolean => {
    for (const step of envelope.trace) steps.set(step.unit, step);
    latest = envelope;
    request.onProgress?.([...steps.values()]);
    return envelope.chainState !== "pending";
  };
  let first: ChainEnvelope;
  try {
    first = await start(request, send, chain);
  } catch (error) {
    // 記録の置き場が無いか、ログイン前の操作が混んでいて、始めなかった。今までの操作は使える。
    if (error instanceof ChainRefusal && !error.unsure
      && (error.code === "CHAIN_UNAVAILABLE" || (request.guest && error.code === "CHAIN_BUSY"))) return request.previous();
    throw error;
  }
  const gone = () => new ChainFailure("result-gone", request.messages?.["result-gone"] ?? COMMON_MESSAGES["result-gone"]!);
  let done = take(first);
  let misses = 0;
  while (!done) {
    if (!request.guest && await follow(chain, latest!.seq, take)) break;
    await sleep(POLL_MS);
    const response = await send(`/api/chains/${chain}/1?afterSeq=${latest!.seq}`).catch(() => null);
    if (!response || await isRelayFailure(response)) {
      if (++misses >= READ_ATTEMPTS) throw gone();
      continue;
    }
    misses = 0;
    // 残す時間が過ぎたか、再起動で消えた。
    if (response.status === 404 || response.status === 410) throw gone();
    done = take(await envelopeOf(response));
  }
  if (latest!.chainState === "succeeded") return latest!.data as T;
  throw chainFailure(latest!.chainState, [...steps.values()], request.messages);
}

import { getAccessToken, getRefreshToken, usesDeviceSession } from "./browser-token-store.js";
import { refreshBrowserAccessToken } from "./browser-refresh.js";
import { wsClient } from "./ws-client.js";
const API_BASE = "";
const POLL_MS = 2e3;
const SILENCE_MS = 1e4;
const START_ATTEMPTS = 3;
const READ_ATTEMPTS = 30;
const COMMON_MESSAGES = {
  refused: "相手のサービスに断られました。時間を置いてやり直してください。",
  unreachable: "相手のサービスにつながりませんでした。時間を置いてやり直してください。",
  "database-failed": "記録を保存できませんでした。時間を置いてやり直してください。",
  "storage-unavailable": "記録を保存できませんでした。時間を置いてやり直してください。",
  interrupted: "サーバーの再起動で途中で止まりました。今の状態を確かめてから、やり直してください。",
  "result-gone": "結果を受け取れませんでした。終わっていることがあります。今の状態を確かめてから、やり直してください。",
  "subject-revoked": "ログインの状態が変わったため止まりました。ログインし直してください。"
};
class ChainRefusal extends Error {
  constructor(status, code, message) {
    super(message);
    this.status = status;
    this.code = code;
  }
  status;
  code;
  unsure = false;
}
class ChainFailure extends Error {
  constructor(kind, message) {
    super(message);
    this.kind = kind;
  }
  kind;
}
function guestSend() {
  const bytes = crypto.getRandomValues(new Uint8Array(32));
  const key = btoa(String.fromCharCode(...bytes)).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
  return (path, init = {}) => fetch(`${API_BASE}${path}`, {
    ...init,
    headers: { ...init.headers, "X-Cernere-Chain-Key": key }
  });
}
async function authorizedFetch(path, init = {}) {
  if (!getAccessToken() && usesDeviceSession()) await refreshBrowserAccessToken();
  const send = () => fetch(`${API_BASE}${path}`, {
    ...init,
    headers: { ...init.headers, Authorization: `Bearer ${getAccessToken() ?? ""}` }
  });
  const response = await send();
  if (response.status !== 401 || !(getRefreshToken() || usesDeviceSession())) return response;
  return await refreshBrowserAccessToken() ? send() : response;
}
async function isRelayFailure(response) {
  if (![502, 503, 504].includes(response.status)) return false;
  const body = await response.clone().json().catch(() => null);
  return !body?.error?.code;
}
async function envelopeOf(response) {
  const body = await response.json().catch(() => null);
  if (response.ok && body?.chainState) return body;
  throw new ChainRefusal(response.status, body?.error?.code ?? "", body?.error?.message ?? `HTTP ${response.status}`);
}
let support = null;
function chainsSupported(send) {
  support ??= send(`/api/chains/${crypto.randomUUID()}/1?afterSeq=0`).then(async (response) => {
    const body = await response.json().catch(() => null);
    return typeof body?.error === "object" && body.error.code === "CHAIN_NOT_FOUND";
  }).catch(() => false).then((supported) => {
    if (!supported) support = null;
    return supported;
  });
  return support;
}
async function start(request, send, chain) {
  const proof = await request.proof?.();
  const body = JSON.stringify({ ...request.fields, ctx: { chain, call: "1", unitLimit: 256 } });
  for (let attempt = 1; ; ++attempt) {
    let response = null;
    let lost;
    try {
      response = await send(request.path, {
        method: "POST",
        headers: { "Content-Type": "application/json", ...proof ? { "X-Cernere-Action-Proof": proof } : {} },
        body
      });
    } catch (error) {
      lost = error;
    }
    if (response && !await isRelayFailure(response)) {
      return envelopeOf(response).catch((error) => {
        if (error instanceof ChainRefusal && attempt > 1) error.unsure = true;
        throw error;
      });
    }
    if (attempt >= START_ATTEMPTS) throw lost ?? new ChainFailure("result-gone", COMMON_MESSAGES["result-gone"]);
    await sleep(POLL_MS);
  }
}
const sleep = (ms) => new Promise((resolve) => {
  setTimeout(resolve, ms);
});
let lastRequestId = 0;
async function follow(chain, afterSeq, take) {
  const requestId = ++lastRequestId;
  return new Promise((resolve) => {
    let timer;
    let leave = () => {
    };
    const finish = (done) => {
      clearTimeout(timer);
      leave();
      resolve(done);
    };
    const wait = () => {
      clearTimeout(timer);
      timer = setTimeout(() => {
        finish(false);
      }, SILENCE_MS);
    };
    leave = wsClient.onMessage((raw) => {
      const message = raw;
      if (message.requestId !== requestId || !message.type.startsWith("chain.")) return;
      if (!message.envelope) finish(false);
      else if (take(message.envelope)) finish(true);
      else wait();
    });
    wait();
    if (!wsClient.send({ type: "chain.read", requestId, chain, call: "1", afterSeq })) finish(false);
  });
}
function chainFailure(state, steps, messages = {}) {
  const kind = steps.find((step) => step.error && step.error.kind !== "child-failed")?.error?.kind ?? state;
  const byState = state === "timed_out" ? "時間内に終わりませんでした。今の状態を確かめてから、やり直してください。" : state === "cancelled" ? "取り消しました。" : "操作に失敗しました。時間を置いてやり直してください。";
  return new ChainFailure(kind, messages[kind] ?? COMMON_MESSAGES[kind] ?? byState);
}
async function runChain(request) {
  const send = request.guest ? guestSend() : authorizedFetch;
  if (!await chainsSupported(send)) return request.previous();
  const chain = crypto.randomUUID();
  const steps = new Map();
  let latest;
  const take = (envelope) => {
    for (const step of envelope.trace) steps.set(step.unit, step);
    latest = envelope;
    request.onProgress?.([...steps.values()]);
    return envelope.chainState !== "pending";
  };
  let first;
  try {
    first = await start(request, send, chain);
  } catch (error) {
    if (error instanceof ChainRefusal && !error.unsure && (error.code === "CHAIN_UNAVAILABLE" || request.guest && error.code === "CHAIN_BUSY")) return request.previous();
    throw error;
  }
  const gone = () => new ChainFailure("result-gone", request.messages?.["result-gone"] ?? COMMON_MESSAGES["result-gone"]);
  let done = take(first);
  let misses = 0;
  while (!done) {
    if (!request.guest && await follow(chain, latest.seq, take)) break;
    await sleep(POLL_MS);
    const response = await send(`/api/chains/${chain}/1?afterSeq=${latest.seq}`).catch(() => null);
    if (!response || await isRelayFailure(response)) {
      if (++misses >= READ_ATTEMPTS) throw gone();
      continue;
    }
    misses = 0;
    if (response.status === 404 || response.status === 410) throw gone();
    done = take(await envelopeOf(response));
  }
  if (latest.chainState === "succeeded") return latest.data;
  throw chainFailure(latest.chainState, [...steps.values()], request.messages);
}
export {
  ChainFailure,
  chainFailure,
  runChain
};

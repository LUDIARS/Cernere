// Discord の返事を待つ登録を、チェーン (spec/feature/process-chain.md) で始めて、終わるまで待つ。
// 応答が途中で失われても、同じ番号で出し直せば二重には作られない。
// Domain: web-frontend
import { call } from "./session.js";

const PATH = "/api/passkey-signup/finish", POLL_MS = 2_000, START_ATTEMPTS = 3, READ_ATTEMPTS = 30;
const LOST = "結果を受け取れませんでした。アカウントは出来ていることがあります。先に、作ったパスキーでログインを試してください。";
const WORDS = {
  "ceremony-expired": "時間が経ったため、作成できませんでした。もう一度「はじめる」を押してください。",
  "registration-invalid": "パスキーを確かめられませんでした。もう一度「はじめる」を押してください。",
  refused: "相手のサービスに断られました。時間を置いてやり直してください。",
  unreachable: "相手のサービスにつながりませんでした。時間を置いてやり直してください。",
  "database-failed": "記録を保存できませんでした。時間を置いてやり直してください。",
  "storage-unavailable": "記録を保存できませんでした。時間を置いてやり直してください。",
};
const LINK_REFUSALS = ["link-invalid", "not-member", "membership-unknown", "link-used"];
const sleep = (ms) => new Promise((resolve) => { setTimeout(resolve, ms); });

/** 1 回送る。途中の中継が失敗したか、届かなかったときは null。 */
async function exchange(path, init) {
  const response = await fetch(path, init).catch(() => null);
  const body = await response?.json().catch(() => null);
  if (body?.chainState) return { state: body };
  return typeof body?.error?.code === "string" ? { refusal: body.error } : null;
}

/** 成功なら、登録の結果。失敗は、画面に出す文の例外 (リンクが使えないときは code が vob_token_invalid)。 */
export async function finishThroughChain(fields) {
  const chain = crypto.randomUUID();
  // 続きを読めるのは、この鍵を持つこの画面だけ。
  const key = btoa(String.fromCharCode(...crypto.getRandomValues(new Uint8Array(32)))).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
  const headers = { "Content-Type": "application/json", "X-Cernere-Chain-Key": key };
  const body = JSON.stringify({ ...fields, ctx: { chain, call: "1", unitLimit: 256 } });
  let answer = null;
  for (let attempt = 0; !answer && attempt < START_ATTEMPTS; ++attempt) {
    if (attempt > 0) await sleep(POLL_MS);
    answer = await exchange(PATH, { method: "POST", headers, body });
    // 混んでいるか、記録の置き場が無くて始めなかった。チェーンを使わない受け口なら使える。
    if (attempt === 0 && ["CHAIN_UNAVAILABLE", "CHAIN_BUSY"].includes(answer?.refusal?.code)) return call("/api/auth/passkey/signup-finish", fields, { guest: true });
  }
  if (answer?.refusal) throw new Error(answer.refusal.message);
  const steps = new Map();
  for (let misses = 0; ;) {
    if (answer?.refusal || (!answer && ++misses >= READ_ATTEMPTS)) throw new Error(LOST);
    const state = answer?.state;
    if (state) {
      misses = 0;
      for (const step of state.trace) steps.set(step.unit, step);
      if (state.chainState === "succeeded") return state.data;
      if (state.chainState !== "pending") break;
      answer = null;
    }
    await sleep(POLL_MS);
    answer = await exchange(`/api/chains/${chain}/1?afterSeq=0`, { headers });
  }
  const reason = [...steps.values()].find((step) => step.error && step.error.kind !== "child-failed")?.error.kind;
  if (LINK_REFUSALS.includes(reason)) throw Object.assign(new Error(reason), { code: "vob_token_invalid" });
  throw new Error(WORDS[reason] ?? LOST);
}

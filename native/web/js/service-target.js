// ほかのサービスから始まったログインの、要求の読み取りと、結果の渡し方。
// 渡してよい相手は、サーバの一覧にある所だけ。一覧が取れなければ、どこへも渡さない。
// Domain: web-frontend

const params = new URLSearchParams(location.search);

/** サービスが付けてきた確認の値 (PKCE と state)。形が違えば null。 */
export function serviceRequest() {
  const client_id = params.get("client_id") ?? "", code_challenge = params.get("code_challenge") ?? "", state = params.get("state") ?? "";
  if (!client_id || !/^[A-Za-z0-9_-]{43}$/.test(code_challenge) || !/^[A-Za-z0-9_-]{32,512}$/.test(state)) return null;
  return { client_id, code_challenge, state, ...(params.get("code_audience") === "kiosk" ? { code_audience: "kiosk" } : {}) };
}

const origin = params.get("origin"), redirectUri = params.get("redirect_uri");
export const target = origin ?? redirectUri;
export const targetMode = origin ? "post_message" : "redirect";

/** 一覧と、端末の登録が使えるか。取れなければ空。 */
export async function policy() {
  const answer = await fetch("/api/auth/composite/allowed-origins").then((response) => response.ok ? response.json() : {}).catch(() => ({}));
  return { origins: Array.isArray(answer.origins) ? answer.origins : [], deviceProof: answer.deviceProof === true };
}

export function allowed(address, origins) {
  try { return origins.includes(new URL(address).origin); } catch { return false; }
}

/** 開いた側の窓へ渡す。渡せる窓が無ければ false。 */
export function hand(address, message) {
  const receiver = window.parent !== window ? window.parent : window.opener;
  if (!receiver) return false;
  receiver.postMessage(message, new URL(address).origin);
  if (window.parent === window) window.close();
  return true;
}

/** ログインの結果を渡す。直前にもう一度、渡してよい相手かを確かめる。 */
export async function deliver(authCode) {
  const { origins } = await policy();
  if (!allowed(target, origins)) throw new Error("許可されていない送信先のため、認証を中止しました。");
  const { state } = serviceRequest();
  if (origin && hand(origin, { type: "cernere:auth", authCode, state })) return;
  if (!redirectUri || !allowed(redirectUri, origins)) throw new Error("結果を渡す相手の画面が見つかりません。元の画面からやり直してください。");
  const url = new URL(redirectUri);
  url.searchParams.set("code", authCode);
  url.searchParams.set("state", state);
  location.href = url.href;
}

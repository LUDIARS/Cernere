import {
  startAuthentication,
  startRegistration
} from "./webauthn.js";
import { authorizeAction } from "./action-auth.js";
import { ChainFailure, runChain } from "./chain-client.js";
import { getAccessToken, setTokens } from "./browser-token-store.js";
import { setStoredUser } from "./api.js";
import { rememberRegisteredPasskeyCookie } from "./login-cookie.js";
const API_BASE = "";
async function post(action, body, opts = {}) {
  const headers = { "Content-Type": "application/json" };
  if (opts.auth) {
    const token = getAccessToken();
    if (!token) throw new Error("ログインが必要です");
    headers.Authorization = `Bearer ${token}`;
  }
  if (opts.proof) headers["X-Cernere-Action-Proof"] = opts.proof;
  const res = await fetch(`${API_BASE}/api/auth/passkey/${action}`, {
    method: "POST",
    headers,
    body: JSON.stringify(body ?? {}),
    credentials: "include"
  });
  const data = await res.json().catch(() => ({}));
  if (!res.ok) {
    const err = new Error(data.error ?? "操作に失敗しました");
    err.code = data.code;
    err.status = res.status;
    throw err;
  }
  return data;
}
function storeSession(data) {
  setTokens(data.accessToken, data.refreshToken);
  setStoredUser({ id: data.user.id, name: data.user.displayName ?? "", email: "", role: data.user.role });
}
const LINK_REFUSALS = new Set(["link-invalid", "not-member", "membership-unknown", "link-used"]);
const MAYBE_CREATED = "結果を受け取れませんでした。アカウントは出来ていることがあります。先に、作ったパスキーでログインを試してください。";
async function finishVobSignup(fields) {
  try {
    return await runChain({
      path: "/api/passkey-signup/finish",
      fields,
      guest: true,
      previous: () => post("signup-finish", fields),
      messages: {
        "ceremony-expired": "時間が経ったため、作成できませんでした。もう一度「はじめる」を押してください。",
        "registration-invalid": "パスキーを確かめられませんでした。もう一度「はじめる」を押してください。",
        interrupted: MAYBE_CREATED,
        "result-gone": MAYBE_CREATED,
        timed_out: MAYBE_CREATED
      }
    });
  } catch (error) {
    if (error instanceof ChainFailure && LINK_REFUSALS.has(error.kind)) throw Object.assign(error, { code: "vob_token_invalid" });
    throw error;
  }
}
async function signupWithPasskey(options = {}) {
  const begin = await post(
    "signup-begin",
    options.venueChallengeId ? { venueChallengeId: options.venueChallengeId } : {}
  );
  const response = await startRegistration({ optionsJSON: begin.options });
  const { signupId } = begin;
  const data = options.vobToken ? await finishVobSignup({ signupId, response, vobToken: options.vobToken }) : await post("signup-finish", {
    signupId,
    response,
    ...options.venueChallengeId ? { venueChallengeId: options.venueChallengeId } : {}
  });
  rememberRegisteredPasskeyCookie();
  storeSession(data);
  return data;
}
const recoveryCode = {
  status() {
    return post("recovery-code-status", {}, { auth: true });
  },
  /**
   * コードを発行し平文を一度だけ受け取る。作成直後・回復確定直後の初回は proof 不要、
   * それ以外 (再発行) は fresh proof を取る。
   */
  async issue(userId, withoutProof) {
    const proof = withoutProof ? void 0 : await authorizeAction("recovery_code.issue", userId);
    return post("recovery-code-issue", {}, { auth: true, proof });
  },
  /** 保留中の回復を取り消す。要求より前からある自分のパスキーで確かめる。 */
  async cancel(requestId) {
    const proof = await authorizeAction("recovery_request.cancel", requestId);
    await post("recovery-request-cancel", { requestId }, { auth: true, proof });
  }
};
const recoveryWithCode = {
  /** QR のコードで新しいパスキーを登録し、回復待機に入る。 */
  async start(code) {
    const begin = await post(
      "recovery-code-begin",
      { code: code.trim() }
    );
    const response = await startRegistration({ optionsJSON: begin.options });
    return post("recovery-code-finish", { ceremonyId: begin.ceremonyId, response });
  },
  /** 待機期限を過ぎた回復を、新しいパスキーで確定してログインする。 */
  async confirm() {
    const begin = await post("recovery-confirm-begin", {});
    const response = await startAuthentication({ optionsJSON: begin.options });
    const data = await post("recovery-confirm-finish", { confirmId: begin.confirmId, response });
    if (data.recovered === true) rememberRegisteredPasskeyCookie();
    storeSession(data);
    return data;
  }
};
const pairing = {
  create() {
    return post("device-link", {}, { auth: true });
  },
  status(pairingId) {
    return post("device-pairing-status", { pairingId }, { auth: true });
  },
  /** 追加する端末に出た 4 桁を入力して、この端末の既存パスキーで承認する。 */
  async approve(status, matchCode) {
    if (!status.approvalResource) throw new Error("承認できる端末がありません");
    if (!/^\d{4}$/.test(matchCode)) throw new Error("4 桁の番号を入力してください");
    const proof = await authorizeAction("passkey.pairing_approve", status.approvalResource);
    await post("device-pairing-approve", { pairingId: status.pairingId, matchCode }, { auth: true, proof });
  },
  async reject(pairingId) {
    await post("device-pairing-reject", { pairingId }, { auth: true });
  },
  /** QR を読んだ端末: token を消費して、追加先のアカウント表示と ceremony を受け取る。 */
  registerBegin(token) {
    return post("device-register-begin", { token });
  },
  /** QR を読んだ端末: パスキーを作り、承認待ちの照合番号を受け取る。セッションは発行されない。 */
  async registerFinish(begin) {
    const response = await startRegistration({ optionsJSON: begin.options });
    return post("device-register-finish", { ceremonyId: begin.ceremonyId, response });
  }
};
export {
  pairing,
  recoveryCode,
  recoveryWithCode,
  signupWithPasskey
};

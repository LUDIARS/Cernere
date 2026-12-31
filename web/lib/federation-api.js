import {
  startRegistration
} from "./webauthn.js";
import { authorizeAction } from "./action-auth.js";
import { rememberRegisteredPasskeyCookie } from "./login-cookie.js";
import { getAccessToken, setTokens } from "./browser-token-store.js";
import { setStoredUser } from "./api.js";
import { joinUrlKind, readJoinToken } from "./federation-qr.js";
const API_BASE = "";
async function post(action, body, opts = {}) {
  const headers = { "Content-Type": "application/json" };
  const token = opts.auth ? getAccessToken() : null;
  if (opts.auth === "required" && !token) throw new Error("ログインが必要です");
  if (token) headers.Authorization = `Bearer ${token}`;
  if (opts.proof) headers["X-Cernere-Action-Proof"] = opts.proof;
  const res = await fetch(`${API_BASE}/api/federation/${action}`, {
    method: "POST",
    headers,
    body: JSON.stringify(body ?? {})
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
const federationDevice = {
  /** この端末で引き継ぎ要求を作る (ログインしていれば既存アカウントとして加わる)。 */
  createRequest(newDevice = false) {
    return post("request-create", {}, newDevice ? {} : { auth: "optional" });
  },
  /** 使っている端末が出した招待 QR を読む。4 桁はこちらに出る。 */
  claimInvite(token, newDevice = false) {
    return post("invite-claim", { token }, newDevice ? {} : { auth: "optional" });
  },
  status(ticket) {
    return post("request-status", { requestId: ticket.requestId, deviceSecret: ticket.deviceSecret });
  },
  /** 新しい端末: 承認済みの要求で、この端末にパスキーを作りアカウントを作って連携に加わる。 */
  async completeAsNewDevice(ticket) {
    const complete = await this.prepareNewDevice(ticket);
    await complete();
  },
  /** Fetch options before the save click so Windows Hello receives fresh user activation. */
  async prepareNewDevice(ticket, platformOnly = false) {
    const begin = await passkeyPost("signup-begin", {});
    let used = false;
    const expiresAt = Date.now() + 12e4;
    return async () => {
      if (used || Date.now() >= expiresAt) throw new Error("登録の準備が期限切れです。もう一度準備してください。");
      used = true;
      const response = await startRegistration({ optionsJSON: platformOnly ? { ...begin.options, authenticatorSelection: { ...begin.options.authenticatorSelection, authenticatorAttachment: "platform" } } : begin.options });
      const data = await passkeyPost("signup-finish", {
        signupId: begin.signupId,
        response,
        federation: { requestId: ticket.requestId, deviceSecret: ticket.deviceSecret }
      });
      rememberRegisteredPasskeyCookie();
      setTokens(data.accessToken, data.refreshToken);
      setStoredUser({ id: data.user.id, name: data.user.displayName ?? "", email: "", role: data.user.role });
    };
  },
  /** 既存アカウント: 承認済みの要求で、このアカウントのパスキーで本人確認して連携に加わる (§4.2)。 */
  async completeAsExistingAccount(ticket) {
    const proof = await authorizeAction("federation.join", ticket.requestId);
    return post("join-complete", { requestId: ticket.requestId, deviceSecret: ticket.deviceSecret }, { auth: "required", proof });
  },
  /** 既存アカウント: このアカウントで使っていたサービス (連携後は見えなくなる)。 */
  async myServices() {
    return (await post("my-services", {}, { auth: "required" })).services;
  }
};
const federationApprover = {
  /** 招待 QR を出す (読む側の端末が 4 桁を表示する)。 */
  createInvite() {
    return post("invite-create", {}, { auth: "required" });
  },
  /** 新しい端末が出した QR を読んだ。 */
  claim(token) {
    return post("request-claim", { token }, { auth: "required" });
  },
  describe(requestId) {
    return post("request-describe", { requestId }, { auth: "required" });
  },
  /** 相手の端末に出た 4 桁を入れ、この端末のパスキーで承認する。 */
  async approve(view, code) {
    if (!/^\d{4}$/.test(code)) throw new Error("4 桁の番号を入力してください");
    const proof = await authorizeAction("federation.approve", view.approvalResource);
    return post("request-approve", { requestId: view.requestId, code }, { auth: "required", proof });
  }
};
const federationSettings = {
  describe() {
    return post("describe", {}, { auth: "required" });
  },
  /** 主を切り替える (今の主のパスキーで承認)。 */
  async setPrimary(view, userId) {
    if (!view.federationId) throw new Error("連携していません");
    const proof = await authorizeAction("federation.set_primary", view.federationId);
    return post("set-primary", { userId, expectedRevision: view.revision }, { auth: "required", proof });
  },
  /** 連携から外す (主による取り外し / 本人の離脱)。 */
  async remove(view, userId) {
    if (!view.federationId) throw new Error("連携していません");
    const proof = await authorizeAction("federation.remove", `${view.federationId}:${userId}`);
    return post("remove", { userId, expectedRevision: view.revision }, { auth: "required", proof });
  }
};
async function passkeyPost(action, body) {
  const res = await fetch(`${API_BASE}/api/auth/passkey/${action}`, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(body),
    credentials: "include"
  });
  const data = await res.json().catch(() => ({}));
  if (!res.ok) throw new Error(data.error ?? "パスキーの作成に失敗しました");
  return data;
}
function federationErrorMessage(error) {
  const err = error;
  if (err.name === "NotAllowedError" || err.name === "AbortError") return "パスキーの操作が完了しませんでした。もう一度お試しください。";
  switch (err.code) {
    case "federation_join_expired":
      return "端末追加の期限が切れました (10 分)。最初からやり直してください。";
    case "federation_join_code_mismatch":
      return "番号が一致しません。相手の端末に出ている 4 桁を確かめてください。";
    case "federation_join_code_locked":
      return "番号を 3 回間違えたため、この端末の追加は無効になりました。最初からやり直してください。";
    case "federation_join_refused":
      return `連携できません: ${err.message}`;
    case "federation_revision_conflict":
      return "別の端末で連携が変更されました。読み直してからもう一度お試しください。";
    default:
      return err.message;
  }
}
export {
  federationApprover,
  federationDevice,
  federationErrorMessage,
  federationSettings,
  joinUrlKind,
  readJoinToken
};

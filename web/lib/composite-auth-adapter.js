import { createDeviceCandidate, deviceRegistration, signDeviceChallenge } from "./composite-device-key.js";
import { auth } from "./api.js";
import { isMobileDevice } from "./device-kind.js";
import { passkeyEnrollmentUrl, shouldOfferPcEnrollment } from "./passkey-enrollment.js";
import { createPkceRequest, readCompositeLoginRequest } from "./composite-pkce.js";
async function postJson(url, body, fallbackError, signal) {
  const res = await fetch(url, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(body),
    signal
  });
  const data = await res.json().catch(() => ({}));
  if (res.status === 403 && data.error === "consent_required" && data.consentUrl) {
    window.location.assign(data.consentUrl);
    return new Promise(() => {
    });
  }
  if (!res.ok) throw new Error(data.error ?? fallbackError);
  return data;
}
class CernereCompositeAuthAdapter {
  /**
   * @param target popup / redirect の送り先。あればサービス向けの authCode として発行させる
   *   (許可待ちのユーザーには出ない)。self モード (Cernere 自身の /login) は null。
   */
  constructor(apiBase = "", target = null, targetMode = "post_message", crossDevice = false, enrollmentReturnTo = null, rememberDevice = false) {
    this.apiBase = apiBase;
    this.target = target;
    this.targetMode = targetMode;
    this.crossDevice = crossDevice;
    this.enrollmentReturnTo = enrollmentReturnTo;
    this.rememberDevice = rememberDevice;
  }
  apiBase;
  target;
  targetMode;
  crossDevice;
  enrollmentReturnTo;
  rememberDevice;
  selfPkce;
  pendingLogin;
  beginning = false;
  candidate;
  lifetime = new AbortController();
  selfRequest() {
    return this.selfPkce ??= createPkceRequest();
  }
  async exchangeSelfCode(code) {
    return auth.exchangeAuthCode(code, (await this.selfRequest()).codeVerifier);
  }
  async passkeyLoginBegin() {
    this.lifetime.signal.throwIfAborted();
    if (this.beginning) throw new Error("Passkey login is already starting");
    this.beginning = true;
    this.pendingLogin = void 0;
    try {
      const serviceRequest = readCompositeLoginRequest(window.location.search);
      if (this.target && !serviceRequest) throw new Error("client_id, S256 code_challenge and state are required");
      this.candidate = this.rememberDevice && this.target && !serviceRequest?.code_audience ? await createDeviceCandidate() : void 0;
      const request = this.target ? {
        ...serviceRequest,
        target: this.target,
        targetMode: this.targetMode,
        ...this.candidate ? { devicePublicKey: this.candidate.publicKey } : {}
      } : { code_challenge: (await this.selfRequest()).codeChallenge };
      const begin = await postJson(`${this.apiBase}/api/auth/passkey/composite-login-begin`, request, "Passkey login start failed", this.lifetime.signal);
      this.lifetime.signal.throwIfAborted();
      this.pendingLogin = { owner: begin.challengeOwner, request };
      if (!this.crossDevice) return begin;
      return { ...begin, options: { ...begin.options, hints: ["hybrid"] } };
    } finally {
      this.beginning = false;
    }
  }
  async passkeyLoginFinish(params) {
    this.lifetime.signal.throwIfAborted();
    const pending = this.pendingLogin;
    this.pendingLogin = void 0;
    if (!pending || pending.owner !== params.challengeOwner) throw new Error("Start a new passkey login");
    const offerEnrollment = this.enrollmentReturnTo !== null && shouldOfferPcEnrollment(params.response.authenticatorAttachment, isMobileDevice(), this.enrollmentReturnTo, window.location.origin, this.crossDevice);
    if (this.target && offerEnrollment && this.enrollmentReturnTo !== null) {
      window.location.assign(`/login?${new URLSearchParams({ redirect: passkeyEnrollmentUrl(this.enrollmentReturnTo) })}`);
      return new Promise(() => {
      });
    }
    const data = await postJson(
      `${this.apiBase}/api/auth/passkey/composite-login-finish`,
      { ...pending.request, ...params },
      "Passkey login failed",
      this.lifetime.signal
    );
    if (this.candidate && typeof pending.request.client_id === "string") {
      if (!data.deviceId) throw new Error("端末を登録できませんでした");
      await deviceRegistration(pending.request.client_id, { deviceId: data.deviceId, key: this.candidate.key });
      this.candidate = void 0;
    }
    if (!data.authCode) throw new Error("Passkey login failed");
    if (offerEnrollment && this.enrollmentReturnTo !== null) {
      await this.exchangeSelfCode(data.authCode);
      window.location.assign(passkeyEnrollmentUrl(this.enrollmentReturnTo));
      return new Promise(() => {
      });
    }
    return { authCode: data.authCode };
  }
  async registeredDeviceCode() {
    const service = readCompositeLoginRequest(window.location.search);
    if (!service || service.code_audience || !this.target) throw new Error("サービスのログイン要求が必要です");
    const registered = await deviceRegistration(service.client_id);
    if (!registered) throw new Error("このブラウザーはまだ登録されていません。パスキーで登録してください。");
    const request = { ...service, deviceId: registered.deviceId, target: this.target, targetMode: this.targetMode };
    const base = this.apiBase + "/api/auth/passkey/device-proof-";
    const { challenge } = await postJson(base + "begin", request, "端末を確認できません", this.lifetime.signal);
    const signature = await signDeviceChallenge(registered, challenge);
    const result = await postJson(
      base + "finish",
      { ...request, challenge, signature },
      "端末を確認できません。パスキーでログインしてください。",
      this.lifetime.signal
    );
    return result.authCode;
  }
  dispose() {
    this.pendingLogin = void 0;
    this.lifetime.abort();
  }
}
export {
  CernereCompositeAuthAdapter
};

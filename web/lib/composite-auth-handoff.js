import { isTargetAllowed } from "./composite-redirect.js";
function resolveSelfRedirectTarget(redirectParam, currentOrigin = window.location.origin) {
  if (!redirectParam?.startsWith("/")) return "/";
  try {
    const base = new URL(currentOrigin);
    const target = new URL(redirectParam, base);
    if (target.origin !== base.origin) return "/";
    return `${target.pathname}${target.search}${target.hash}`;
  } catch {
    return "/";
  }
}
class CompositeAuthHandoff {
  constructor(opts) {
    this.opts = opts;
  }
  opts;
  /** サーバ許可リスト (composite/allowed-origins)。 取得前は空 = すべて不許可。 */
  allowedOrigins = [];
  setAllowedOrigins(origins) {
    this.allowedOrigins = origins;
  }
  /**
   * authCode を呼び出し元へ渡す。 失敗は onError で通知し、 例外は投げない。
   * @implements SPEC-COMPOSITE-AUTHCODE-HANDOFF
   */
  deliver(authCode) {
    const { self, origin, redirectUri, redirectParam, exchange, onError } = this.opts;
    if (self) {
      void exchange(authCode).then(() => {
        window.location.href = resolveSelfRedirectTarget(redirectParam);
      }).catch((err) => {
        onError(err instanceof Error ? err.message : "ログインの完了に失敗しました");
      });
      return;
    }
    const receiver = window.parent !== window ? window.parent : window.opener;
    if (origin && receiver) {
      if (!isTargetAllowed(origin, this.allowedOrigins)) {
        onError("許可されていない送信先のため認証を中止しました。");
        return;
      }
      receiver.postMessage({ type: "cernere:auth", authCode, state: this.opts.state }, new URL(origin).origin);
      if (window.parent === window) window.close();
      return;
    }
    if (redirectUri) {
      if (!isTargetAllowed(redirectUri, this.allowedOrigins)) {
        onError("許可されていないリダイレクト先のため認証を中止しました。");
        return;
      }
      const url = new URL(redirectUri);
      url.searchParams.set("code", authCode);
      if (this.opts.state) url.searchParams.set("state", this.opts.state);
      window.location.href = url.toString();
      return;
    }
    onError("送信先が指定されていません。");
  }
}
export {
  CompositeAuthHandoff,
  resolveSelfRedirectTarget
};

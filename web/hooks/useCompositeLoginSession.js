import { useEffect, useMemo, useState } from "/vendor/react.js";
import { getAccessToken } from "../lib/api.js";
import { CernereCompositeAuthAdapter } from "../lib/composite-auth-adapter.js";
import { CompositeAuthHandoff, resolveSelfRedirectTarget } from "../lib/composite-auth-handoff.js";
import { fetchAllowedOrigins, isTargetAllowed } from "../lib/composite-redirect.js";
import { wantsCrossDevice } from "../pages/continue/continue-links.js";
import { readCompositeLoginRequest } from "../lib/composite-pkce.js";
const TARGET_CHECK_PENDING = "送信先を確認しています…";
function useCompositeLoginSession(args) {
  const { self, origin, redirectUri, redirectParam, apiBase } = args;
  const crossDevice = args.crossDevice ?? wantsCrossDevice(window.location.search);
  const enrollAfterLogin = args.enrollAfterLogin ?? true;
  const [blockedReason, setBlockedReason] = useState(self ? "" : TARGET_CHECK_PENDING);
  const [handoffError, setHandoffError] = useState("");
  const [passkeyAutoReady, setPasskeyAutoReady] = useState(self);
  const adapter = useMemo(
    () => new CernereCompositeAuthAdapter(
      apiBase,
      self ? null : origin ?? redirectUri,
      origin ? "post_message" : "redirect",
      // 引き継ぎメニューの ①: 別の端末のパスキー (QR) を先に出させる。
      crossDevice,
      enrollAfterLogin ? self ? resolveSelfRedirectTarget(redirectParam ?? "/", window.location.origin) : window.location.pathname + window.location.search : null,
      args.rememberDevice
    ),
    [apiBase, self, origin, redirectUri, redirectParam, crossDevice, enrollAfterLogin, args.rememberDevice]
  );
  useEffect(() => () => adapter.dispose(), [adapter]);
  const handoff = useMemo(() => new CompositeAuthHandoff({
    self,
    origin,
    redirectUri,
    redirectParam,
    exchange: (code) => adapter.exchangeSelfCode(code),
    state: readCompositeLoginRequest(window.location.search)?.state,
    onError: setHandoffError
  }), [self, origin, redirectUri, redirectParam, adapter]);
  useEffect(() => {
    if (self) {
      setBlockedReason("");
      return;
    }
    let cancelled = false;
    setBlockedReason(TARGET_CHECK_PENDING);
    setPasskeyAutoReady(false);
    void (async () => {
      const allowed = await fetchAllowedOrigins();
      if (cancelled) return;
      handoff.setAllowedOrigins(allowed);
      const target = origin ?? redirectUri;
      const serviceRequest = readCompositeLoginRequest(window.location.search);
      if (!serviceRequest) {
        setBlockedReason("サービスのログイン要求が不完全です。元の画面からやり直してください。");
        return;
      }
      if (!target) {
        setBlockedReason("送信先が指定されていません (origin / redirect_uri が必要です)。");
        return;
      }
      if (!isTargetAllowed(target, allowed)) {
        setBlockedReason("許可されていない送信先です。この画面は安全に続行できません。");
        return;
      }
      if (args.registeredDevice) {
        try {
          const code = await adapter.registeredDeviceCode();
          if (!cancelled) handoff.deliver(code);
        } catch (error) {
          if (!cancelled) setBlockedReason(error instanceof Error ? error.message : "登録端末を確認できませんでした。");
        }
        return;
      }
      const token = getAccessToken();
      if (token && !crossDevice && !args.rememberDevice) {
        try {
          const res = await fetch(`${apiBase}/api/auth/composite-session-code`, {
            method: "POST",
            headers: { "content-type": "application/json", authorization: `Bearer ${token}` },
            body: JSON.stringify({ ...serviceRequest, target, targetMode: origin ? "post_message" : "redirect" })
          });
          if (!cancelled && res.ok) {
            const body = await res.json().catch(() => null);
            if (body?.authCode) {
              handoff.deliver(body.authCode);
              return;
            }
          }
          if (!cancelled && res.status === 403) {
            const body = await res.json().catch(() => null);
            if (body?.code === "consent_required" && body.consentUrl) {
              window.location.assign(body.consentUrl);
              return;
            }
            if (body?.code === "approval_required") {
              setBlockedReason("Cernere の利用許可を待っています。Cernere の「利用許可」画面 (/access) から申請し、許可されてからもう一度開いてください。");
              return;
            }
          }
        } catch {
        }
      }
      if (!cancelled) {
        setBlockedReason("");
        setPasskeyAutoReady(true);
      }
    })();
    return () => {
      cancelled = true;
    };
  }, [self, origin, redirectUri, apiBase, handoff, crossDevice, adapter, args.rememberDevice, args.registeredDevice]);
  const deliver = (authCode) => {
    setHandoffError("");
    handoff.deliver(authCode);
  };
  return { adapter, blockedReason, handoffError, passkeyAutoReady, deliver };
}
export {
  useCompositeLoginSession
};

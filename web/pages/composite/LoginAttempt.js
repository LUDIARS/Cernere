import { jsx } from "/vendor/jsx.js";
import { useEffect, useState } from "/vendor/react.js";
import { usePasskeyLogin } from "/composite/index.js";
import { useCompositeLoginSession } from "../../hooks/useCompositeLoginSession.js";
function LoginAttempt({ self, choice, onBusy }) {
  const params = new URLSearchParams(window.location.search);
  const [error, setError] = useState("");
  const [delivering, setDelivering] = useState(false);
  const session = useCompositeLoginSession({
    self,
    origin: self ? null : params.get("origin"),
    redirectUri: self ? null : params.get("redirect_uri"),
    redirectParam: params.get("redirect"),
    apiBase: "",
    rememberDevice: choice.rememberDevice,
    registeredDevice: choice.registeredDevice,
    crossDevice: choice.crossDevice,
    enrollAfterLogin: params.get("device_add_skipped") !== "1"
  });
  const passkey = usePasskeyLogin({
    api: session.adapter,
    autoStartReady: session.passkeyAutoReady,
    onResponse: (response) => {
      if (response.authCode) {
        setDelivering(true);
        session.deliver(response.authCode);
      } else setError(response.error ?? "ログインできませんでした。もう一度お試しください。");
    },
    onError: setError
  });
  const message = error || session.handoffError || session.blockedReason || (passkey.phase === "unsupported" ? "このブラウザはパスキーに対応していません。" : "") || (passkey.phase === "fallback" ? "ログインは完了していません。もう一度お試しください。" : "");
  useEffect(() => {
    const waiting = session.blockedReason === "送信先を確認しています…";
    onBusy(waiting || delivering && !session.handoffError || !message && (passkey.phase === "running" || !passkey.hasAttempted));
  }, [onBusy, message, session.blockedReason, passkey.phase, passkey.hasAttempted, delivering, session.handoffError]);
  return jsx("p", { role: "status", style: { fontSize: "0.85rem", color: "var(--text-muted, #888)", overflowWrap: "anywhere" }, children: message || "認証を進めています…" });
}
export {
  LoginAttempt
};

import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { useState } from "/vendor/react.js";
import { LoginDivider } from "./LoginDivider.js";
import { DEFAULT_LABELS } from "./login-labels.js";
import { hintStyle, subtleLinkStyle } from "./login-styles.js";
import { PasskeyLoginSection } from "./PasskeyLoginSection.js";
import { passkeyAbortOutcome } from "./passkey-continue.js";
import { usePasskeyLogin } from "./usePasskeyLogin.js";
const errorStyle = {
  background: "rgba(248, 81, 73, 0.1)",
  border: "1px solid var(--red, #ef4444)",
  borderRadius: "4px",
  padding: "0.5rem 0.75rem",
  marginBottom: "1rem",
  fontSize: "0.85rem",
  color: "var(--red, #ef4444)"
};
function CompositeLogin(props) {
  const l = { ...DEFAULT_LABELS, ...props.labels };
  const { authApi, onAuthCode, onCreateAccount, recoverUrl, passkeyAutoStart = true } = props;
  const [error, setError] = useState("");
  const [creating, setCreating] = useState(false);
  const handleResponse = (r) => {
    if (r.authCode) {
      onAuthCode(r.authCode);
      return;
    }
    throw new Error(r.error ?? "Unexpected authentication response");
  };
  const startCreate = async () => {
    if (!onCreateAccount) return;
    setError("");
    setCreating(true);
    try {
      await onCreateAccount();
    } catch (err) {
      setError(err instanceof Error ? err.message : "Could not start account creation");
    } finally {
      setCreating(false);
    }
  };
  const passkey = usePasskeyLogin({
    api: authApi,
    autoStartReady: passkeyAutoStart,
    onResponse: (r) => {
      try {
        handleResponse(r);
      } catch (err) {
        setError(err instanceof Error ? err.message : "Authentication failed");
      }
    },
    onError: setError,
    onManualAbort: () => {
      if (passkeyAbortOutcome({ manual: true, canCreate: Boolean(onCreateAccount) }) === "create") void startCreate();
    }
  });
  const showChoices = passkey.phase === "fallback" || passkey.phase === "unsupported";
  return jsxs(
    "div",
    {
      className: props.className,
      style: {
        width: "100%",
        maxWidth: 400,
        background: "var(--bg-surface, #fff)",
        border: "1px solid var(--border, #ccc)",
        borderRadius: "var(--radius, 8px)",
        padding: "2rem",
        boxSizing: "border-box",
        ...props.style
      },
      children: [
        jsxs("div", { style: { textAlign: "center", marginBottom: "1.5rem" }, children: [
          jsx("h1", { style: { fontSize: "1.5rem", fontWeight: 700, marginBottom: "0.25rem" }, children: l.title }),
          jsx("p", { style: { color: "var(--text-muted, #888)", fontSize: "0.85rem" }, children: l.subtitle })
        ] }),
        error && jsx("div", { role: "alert", style: errorStyle, children: error }),
        jsx(
          PasskeyLoginSection,
          {
            phase: passkey.phase,
            hasAttempted: passkey.hasAttempted,
            hasError: Boolean(error),
            onStart: () => {
              setError("");
              passkey.start();
            },
            labels: l
          }
        ),
        showChoices && jsxs("div", { style: { marginTop: "1.25rem" }, children: [
          jsx("p", { style: { fontSize: "0.9rem", fontWeight: 600, marginBottom: "0.25rem" }, children: l.otherDeviceTitle }),
          jsx("p", { style: hintStyle, children: l.otherDeviceHint }),
          recoverUrl && jsx("p", { style: { ...hintStyle, marginTop: "0.5rem" }, children: jsx("a", { href: recoverUrl, style: subtleLinkStyle, children: l.recoverWithQr }) }),
          onCreateAccount && jsx("p", { style: { ...hintStyle, marginTop: "0.5rem" }, children: creating ? l.processing : l.createAccountHint })
        ] }),
        props.alternatives && jsxs(Fragment, { children: [
          jsx(LoginDivider, { label: props.alternativesLabel ?? l.orContinueWith }),
          props.alternatives
        ] })
      ]
    }
  );
}
export {
  CompositeLogin
};

import { jsx } from "/vendor/jsx.js";
import { useEffect, useState } from "/vendor/react.js";
import { fetchAllowedOrigins, isTargetAllowed } from "../../lib/composite-redirect.js";
function CompositeCallbackPage() {
  const [error, setError] = useState(null);
  useEffect(() => {
    let cancelled = false;
    void (async () => {
      const params = new URLSearchParams(window.location.search);
      const code = params.get("code");
      const origin = params.get("origin");
      if (!code) {
        setError("No auth code received.");
        return;
      }
      if (!origin) {
        setError("No target origin specified.");
        return;
      }
      const allowed = await fetchAllowedOrigins();
      if (cancelled) return;
      if (!isTargetAllowed(origin, allowed)) {
        setError("許可されていない送信先のため認証を中止しました。");
        return;
      }
      const targetOrigin = new URL(origin).origin;
      if (window.opener) {
        window.opener.postMessage({ type: "cernere:auth", authCode: code }, targetOrigin);
        window.close();
      } else {
        try {
          window.parent.postMessage({ type: "cernere:auth", authCode: code }, targetOrigin);
        } catch {
          setError("Failed to send auth code to parent window.");
        }
      }
    })();
    return () => {
      cancelled = true;
    };
  }, []);
  return jsx(
    "div",
    {
      style: {
        minHeight: "100vh",
        display: "flex",
        alignItems: "center",
        justifyContent: "center",
        background: "var(--bg)"
      },
      children: jsx("div", { style: { textAlign: "center", color: "var(--text-muted)" }, children: error ? jsx("p", { style: { color: "var(--red)" }, children: error }) : jsx("p", { children: "Completing authentication..." }) })
    }
  );
}
export {
  CompositeCallbackPage
};

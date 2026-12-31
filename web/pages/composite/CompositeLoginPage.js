import { jsx, jsxs } from "/vendor/jsx.js";
import { useState } from "/vendor/react.js";
import { LoginEntry } from "./LoginEntry.js";
import { LoginAttempt } from "./LoginAttempt.js";
import { OnsiteLogin } from "./OnsiteLogin.js";
import { resolveSelfRedirectTarget } from "../../lib/composite-auth-handoff.js";
function CompositeLoginPage({ self = false } = {}) {
  const [attempt, setAttempt] = useState(null);
  const [busy, setBusy] = useState(false);
  const [onsiteActive, setOnsiteActive] = useState(false);
  const params = new URLSearchParams(window.location.search);
  const embedded = window.self !== window.top;
  const returnTo = self ? resolveSelfRedirectTarget(params.get("redirect") ?? "/", window.location.origin) : window.location.pathname + window.location.search;
  const start = (choice) => {
    setBusy(true);
    setAttempt((previous) => ({ ...choice, id: (previous?.id ?? 0) + 1 }));
  };
  return jsx("main", { style: { minHeight: embedded ? void 0 : "100vh", display: "flex", alignItems: "center", justifyContent: "center", background: embedded ? "transparent" : "var(--bg)", padding: embedded ? 0 : "1rem", boxSizing: "border-box" }, children: jsxs(LoginEntry, { returnTo, onLogin: start, busy: busy || onsiteActive, children: [
    !self && !attempt && jsx(OnsiteLogin, { onActive: setOnsiteActive }),
    attempt && jsx(LoginAttempt, { self, choice: attempt, onBusy: setBusy }, attempt.id)
  ] }) });
}
export {
  CompositeLoginPage
};

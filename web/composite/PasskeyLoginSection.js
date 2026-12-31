import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { hintStyle, primaryButtonStyle } from "./login-styles.js";
function PasskeyLoginSection({
  phase,
  hasAttempted,
  hasError,
  onStart,
  labels: l
}) {
  const busy = phase === "running";
  return jsxs(Fragment, { children: [
    jsx("button", { type: "button", onClick: onStart, disabled: busy, style: { ...primaryButtonStyle(busy), marginTop: 0 }, children: busy ? l.passkeyRunning : hasAttempted ? l.passkeyRetry : l.passkeyContinue }),
    phase === "unsupported" && jsx("p", { style: { ...hintStyle, marginTop: "0.5rem" }, children: l.passkeyUnsupported }),
    phase === "fallback" && !hasError && jsx("p", { style: { ...hintStyle, marginTop: "0.5rem" }, children: l.passkeyNotCompleted })
  ] });
}
export {
  PasskeyLoginSection
};

import { jsx, jsxs } from "/vendor/jsx.js";
import { useState } from "/vendor/react.js";
import { isDeviceEnrollmentDismissed, setDeviceEnrollmentDismissed } from "../../lib/device-enrollment-preference.js";
import { skipDeviceEnrollmentUrl } from "../../lib/passkey-enrollment.js";
import { bodyTextStyle, secondaryButton } from "../security/panel-styles.js";
function DeviceEnrollmentPreference({ returnTo, busy }) {
  const [dismissed, setDismissed] = useState(isDeviceEnrollmentDismissed);
  return jsxs("section", { children: [
    jsxs("label", { style: { display: "flex", alignItems: "center", gap: "0.5rem" }, children: [
      jsx("input", { type: "checkbox", checked: dismissed, disabled: busy, onChange: (event) => {
        setDismissed(event.target.checked);
        setDeviceEnrollmentDismissed(event.target.checked);
      }, style: { width: "1rem", height: "1rem", margin: 0, padding: 0 } }),
      "次から表示しない"
    ] }),
    jsx("p", { style: bodyTextStyle, children: "このブラウザでの案内を省略します。端末は設定からいつでも追加できます。" }),
    jsx("button", { type: "button", disabled: busy, style: secondaryButton(busy), onClick: () => {
      window.location.assign(skipDeviceEnrollmentUrl(returnTo));
    }, children: "今は追加せずに続ける" })
  ] });
}
export {
  DeviceEnrollmentPreference
};

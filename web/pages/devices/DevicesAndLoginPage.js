import { jsx, jsxs } from "/vendor/jsx.js";
import { Link } from "/vendor/router.js";
import { AlertTargetsPanel } from "../../components/security/AlertTargetsPanel.js";
import { PairingPanel } from "../../components/security/PairingPanel.js";
import { bodyTextStyle, pageStyle, panelStyle, panelTitleStyle } from "../../components/security/panel-styles.js";
import { useAuth } from "../../contexts/AuthContext.js";
import { LinkedAccountsSection } from "../LinkedAccountsSection.js";
import { MfaSettingsSection } from "../MfaSettingsSection.js";
import { DeviceSessionsPanel } from "./DeviceSessionsPanel.js";
import { PasskeySection } from "./PasskeySection.js";
import { RecoveryPanels, SecurityEventsPanel } from "./SecuritySections.js";
function DevicesAndLoginPage() {
  const { user } = useAuth();
  return jsxs("main", { style: pageStyle, children: [
    jsx("h1", { style: { fontSize: "1.4rem", fontWeight: 700 }, children: "端末とログイン" }),
    jsx(PasskeySection, {}),
    jsx(PairingPanel, { title: "📱 別の端末を追加する" }),
    jsx(RecoveryPanels, {}),
    jsx(DeviceSessionsPanel, {}),
    jsx(LinkedAccountsSection, {}),
    user?.id && jsx(MfaSettingsSection, { userId: user.id }),
    jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: "アカウントの連携" }),
      jsxs("p", { style: bodyTextStyle, children: [
        "別のアカウントの端末をこのアカウントにまとめるときは、",
        jsx(Link, { to: "/settings/federation", children: "アカウントの連携" }),
        " を開きます。"
      ] })
    ] }),
    jsx(SecurityEventsPanel, {}),
    jsx(AlertTargetsPanel, {})
  ] });
}
export {
  DevicesAndLoginPage
};

import { jsx, jsxs } from "/vendor/jsx.js";
import { bodyTextStyle, messageStyle, panelStyle, panelTitleStyle, secondaryButton } from "../../components/security/panel-styles.js";
const MESSAGES = {
  starting: "会場のネットワークを確認しています…",
  checking: "会場のネットワークを確認しています…",
  unreachable: "会場の Wi-Fi に接続してください。接続すると自動で確認します。",
  verified: "会場のネットワークを確認しました。この会場の組織のメンバーとして登録します。",
  expired: "会場のネットワークを確認できませんでした。会場の Wi-Fi に接続してから、もう一度確かめてください。",
  unavailable: "いまは会場の確認ができません。"
};
function VenueCheckPanel({ state, outsideVenue, busy, onRetry, onOutsideVenueChange }) {
  const verified = state.phase === "verified";
  const canRetry = state.phase === "expired" || state.phase === "unavailable" || state.phase === "unreachable";
  return jsxs("div", { style: panelStyle, children: [
    jsx("h2", { style: panelTitleStyle, children: "📶 会場の確認" }),
    jsx("div", { role: "status", style: messageStyle(!verified && state.phase !== "starting" && state.phase !== "checking"), children: MESSAGES[state.phase] }),
    canRetry && jsx("button", { type: "button", onClick: onRetry, disabled: busy, style: { ...secondaryButton(busy), marginTop: "0.5rem" }, children: "もう一度確かめる" }),
    !verified && jsxs("label", { style: { ...bodyTextStyle, display: "flex", gap: "0.5rem", alignItems: "flex-start", marginTop: "0.75rem" }, children: [
      jsx(
        "input",
        {
          type: "checkbox",
          checked: outsideVenue,
          disabled: busy,
          onChange: (e) => onOutsideVenueChange(e.target.checked)
        }
      ),
      jsx("span", { children: "会場の外から登録を続ける (例外)。管理者が確認するまで使えず、確認の結果、登録が認められないことがあります。" })
    ] })
  ] });
}
export {
  VenueCheckPanel
};

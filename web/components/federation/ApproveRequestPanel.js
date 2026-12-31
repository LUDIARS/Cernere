import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { useState } from "/vendor/react.js";
import { federationApprover, federationErrorMessage } from "../../lib/federation-api.js";
import { bodyTextStyle, inputStyle, messageStyle, panelStyle, panelTitleStyle, primaryButton } from "../security/panel-styles.js";
import { ServiceUsageWarning } from "./ServiceUsageWarning.js";
function ApproveRequestPanel({ view, onChange }) {
  const [code, setCode] = useState("");
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const approve = async () => {
    setBusy(true);
    setError("");
    try {
      onChange(await federationApprover.approve(view, code.trim()));
    } catch (e) {
      setError(federationErrorMessage(e));
      if (e.code === "federation_join_code_locked") onChange({ ...view, state: "locked" });
    } finally {
      setBusy(false);
    }
  };
  const existing = view.kind === "existing_account";
  return jsxs("div", { style: panelStyle, children: [
    jsxs("h2", { style: panelTitleStyle, children: [
      "🔗 ",
      existing ? "アカウントの連携を承認する" : "端末の追加を承認する"
    ] }),
    error && jsx("div", { role: "alert", style: messageStyle(true), children: error }),
    view.state === "approved" || view.state === "completed" ? jsxs("div", { style: messageStyle(false), children: [
      "承認しました。",
      existing ? "相手のアカウントでパスキーの確認を終えると連携します。" : "相手の端末でパスキーを作ると、この端末と同じアカウントとして使えるようになります。"
    ] }) : view.state === "locked" ? jsx("p", { style: bodyTextStyle, children: "この端末の追加は無効になりました。最初からやり直してください。" }) : view.state === "open" ? jsx("p", { style: bodyTextStyle, children: "相手の端末で QR を読むのを待っています…" }) : jsxs(Fragment, { children: [
      jsxs("p", { style: { ...bodyTextStyle, color: "var(--text)" }, children: [
        jsx("strong", { children: view.device ?? "別の端末" }),
        " が",
        existing ? "既存のアカウントとして" : "",
        "このアカウントに加わろうとしています。 その端末の画面に出ている ",
        jsx("strong", { children: "4 桁の番号" }),
        " を入力し、この端末のパスキーで承認してください。 自分の端末でなければ承認しないでください。"
      ] }),
      existing && jsx(ServiceUsageWarning, { services: view.joinerServices, subject: "相手のアカウント" }),
      jsx(
        "input",
        {
          inputMode: "numeric",
          autoComplete: "one-time-code",
          pattern: "[0-9]{4}",
          maxLength: 4,
          value: code,
          onChange: (e) => setCode(e.target.value.replace(/\D/g, "")),
          placeholder: "0000",
          "aria-label": "相手の端末に出ている 4 桁の番号",
          style: { ...inputStyle, maxWidth: "8rem", letterSpacing: "0.3em", textAlign: "center", fontFamily: "monospace" }
        }
      ),
      jsx("div", { style: { marginTop: "0.75rem" }, children: jsx("button", { type: "button", onClick: () => {
        void approve();
      }, disabled: busy || code.length !== 4, style: primaryButton(busy || code.length !== 4), children: busy ? "パスキーを確認しています…" : "パスキーで承認する" }) })
    ] })
  ] });
}
export {
  ApproveRequestPanel
};

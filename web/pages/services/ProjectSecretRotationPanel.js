import { jsx, jsxs } from "/vendor/jsx.js";
import { useState } from "/vendor/react.js";
import { credentialEnvNames } from "./project-login-settings.js";
function ProjectSecretRotationPanel({ projectKey, onRotate }) {
  const [confirming, setConfirming] = useState(false);
  const [rotating, setRotating] = useState(false);
  const [issued, setIssued] = useState(null);
  const [error, setError] = useState(null);
  const names = credentialEnvNames(projectKey);
  const rotate = async () => {
    setError(null);
    setRotating(true);
    try {
      setIssued(await onRotate());
      setConfirming(false);
    } catch (err) {
      setError(err.message);
    } finally {
      setRotating(false);
    }
  };
  const copy = (value) => {
    void navigator.clipboard?.writeText(value);
  };
  return jsxs("div", { style: { marginBottom: "1rem", padding: "1rem", background: "var(--bg-surface)", border: "1px solid var(--border)", borderRadius: "6px" }, children: [
    jsx("h3", { style: { fontSize: "0.9rem", fontWeight: 600, marginBottom: "0.25rem" }, children: "サービスの鍵" }),
    jsxs("p", { style: { fontSize: "0.75rem", color: "var(--text-muted)", marginBottom: "0.75rem" }, children: [
      "サービスが Cernere に自分を名乗るための鍵です。作り直すと前の鍵はすぐ使えなくなります。 新しい鍵はこの画面に 1 回だけ表示されるので、Excubitor の Vault の画面で",
      jsxs("code", { children: [
        " ",
        names.clientId,
        " "
      ] }),
      " と ",
      jsxs("code", { children: [
        " ",
        names.clientSecret,
        " "
      ] }),
      " に貼り、使うサービスに紐付けてください。"
    ] }),
    issued ? jsxs("div", { style: { fontSize: "0.8rem" }, children: [
      jsx("p", { style: { fontWeight: 600, marginBottom: "0.5rem" }, children: "新しい鍵 (この画面を離れると二度と表示できません)" }),
      [
        { name: names.clientId, value: issued.clientId },
        { name: names.clientSecret, value: issued.clientSecret }
      ].map((row) => jsxs("div", { style: { marginBottom: "0.5rem" }, children: [
        jsx("div", { style: { color: "var(--text-muted)" }, children: jsx("code", { children: row.name }) }),
        jsxs("div", { style: { display: "flex", gap: "0.5rem", alignItems: "center" }, children: [
          jsx("code", { style: { wordBreak: "break-all", flex: 1 }, children: row.value }),
          jsx("button", { onClick: () => copy(row.value), children: "コピー" })
        ] })
      ] }, row.name)),
      jsx("button", { onClick: () => setIssued(null), children: "貼り終えたので閉じる" })
    ] }) : confirming ? jsxs("div", { style: { display: "flex", gap: "0.5rem", alignItems: "center", flexWrap: "wrap" }, children: [
      jsx("span", { style: { fontSize: "0.8rem", color: "var(--red)" }, children: "前の鍵は使えなくなります。作り直しますか？" }),
      jsx("button", { className: "primary", onClick: rotate, disabled: rotating, children: rotating ? "作っています…" : "作り直す" }),
      jsx("button", { onClick: () => setConfirming(false), disabled: rotating, children: "やめる" })
    ] }) : jsx("button", { onClick: () => setConfirming(true), children: "鍵を作り直す" }),
    error && jsx("p", { style: { fontSize: "0.8rem", color: "var(--red)", marginTop: "0.5rem" }, children: error })
  ] });
}
export {
  ProjectSecretRotationPanel
};

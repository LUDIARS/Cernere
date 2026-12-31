import { jsx, jsxs } from "/vendor/jsx.js";
import { useState } from "/vendor/react.js";
function MonitorGrantForm({ disabled, send }) {
  const [subject, setSubject] = useState("");
  const [audience, setAudience] = useState("");
  const submit = (event) => {
    event.preventDefault();
    if (disabled) return;
    if (window.confirm(`${subject} から ${audience} への監視を許可します。逆方向は別の許可が必要です。続けますか？`)) {
      void send("grant", { subject, audience, action: "monitor", resource: `node:${audience}` });
    }
  };
  return jsxs("section", { children: [
    jsx("h3", { children: "2. 監視を許可" }),
    jsx("p", { children: "登録済みの拠点を指定します。許可は片方向です。サービス操作や秘密情報の取得は「3. 操作・取得を許可」で別に許可します。" }),
    jsx("form", { onSubmit: submit, children: jsxs("fieldset", { disabled, children: [
      jsxs("label", { children: [
        "監視する拠点 ID",
        jsx("input", { required: true, maxLength: 128, pattern: "[a-z0-9][a-z0-9._\\-]*/[a-z0-9][a-z0-9._\\-]*", value: subject, onChange: (e) => setSubject(e.target.value) })
      ] }),
      jsxs("label", { children: [
        "監視される拠点 ID",
        jsx("input", { required: true, maxLength: 128, pattern: "[a-z0-9][a-z0-9._\\-]*/[a-z0-9][a-z0-9._\\-]*", value: audience, onChange: (e) => setAudience(e.target.value) })
      ] }),
      jsx("button", { type: "submit", children: "内容を確認して許可" })
    ] }) })
  ] });
}
export {
  MonitorGrantForm
};

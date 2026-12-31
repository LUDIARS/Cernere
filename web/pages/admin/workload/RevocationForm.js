import { jsx, jsxs } from "/vendor/jsx.js";
import { useState } from "/vendor/react.js";
function RevocationForm({ disabled, send }) {
  const [action, setAction] = useState("revoke_principal");
  const [id, setId] = useState("");
  const submit = (event) => {
    event.preventDefault();
    if (disabled) return;
    if (window.confirm(`指定した登録を失効させます（${action}: ${id}）。元に戻せません。続けますか？`)) {
      void send(action, { id });
    }
  };
  return jsxs("section", { children: [
    jsx("h3", { children: "登録・許可を失効" }),
    jsx("p", { children: "登録時の結果に記載された ID を指定します。拠点自体を失効させると、その拠点の認証が停止します。" }),
    jsx("form", { onSubmit: submit, children: jsxs("fieldset", { disabled, children: [
      jsxs("label", { children: [
        "対象",
        jsxs("select", { value: action, onChange: (e) => {
          setAction(e.target.value);
          setId("");
        }, children: [
          jsx("option", { value: "revoke_principal", children: "拠点" }),
          jsx("option", { value: "revoke_key", children: "公開鍵" }),
          jsx("option", { value: "revoke_grant", children: "許可（監視・操作・取得）" })
        ] })
      ] }),
      jsxs("label", { children: [
        "失効させる ID",
        jsx("input", { required: true, maxLength: 128, value: id, onChange: (e) => setId(e.target.value) })
      ] }),
      jsx("button", { type: "submit", children: "内容を確認して失効" })
    ] }) })
  ] });
}
export {
  RevocationForm
};

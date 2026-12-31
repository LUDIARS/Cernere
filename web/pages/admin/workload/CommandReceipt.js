import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
function CommandReceipt({ receipt, dismiss }) {
  return jsxs("section", { "aria-label": "操作結果", children: [
    jsx("h3", { children: "操作結果" }),
    "id" in receipt && jsxs("p", { children: [
      "ID: ",
      jsx("code", { children: receipt.id })
    ] }),
    "client_secret" in receipt && jsxs(Fragment, { children: [
      jsx("p", { children: "秘密情報はこの画面で一度だけ表示します。対象拠点の Vault に保管してください。閉じたりページを離れたりすると再表示できません。" }),
      jsxs("p", { children: [
        "鍵 ID: ",
        jsx("code", { children: receipt.key_id })
      ] }),
      jsxs("p", { children: [
        "クライアント ID: ",
        jsx("code", { children: receipt.client_id })
      ] }),
      jsxs("details", { children: [
        jsx("summary", { children: "クライアントの秘密情報を表示" }),
        jsx("pre", { style: { whiteSpace: "pre-wrap", overflowWrap: "anywhere" }, children: receipt.client_secret })
      ] })
    ] }),
    "revoked" in receipt && jsx("p", { children: receipt.revoked ? "失効処理を受け付けました。" : "失効を確認できませんでした。" }),
    jsx("button", { onClick: dismiss, children: "結果を確認して閉じる" })
  ] });
}
export {
  CommandReceipt
};

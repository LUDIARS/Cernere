import { jsx, jsxs } from "/vendor/jsx.js";
import { useState } from "/vendor/react.js";
import { pageStyle, panelStyle, primaryButton } from "../components/security/panel-styles.js";
import { readReturnPath } from "./onboarding/onboarding-return.js";
function RecoveryEntryPage() {
  const [contact, setContact] = useState(false);
  const returnTo = readReturnPath(typeof window === "undefined" ? "" : window.location.search);
  return jsxs("main", { style: pageStyle, children: [
    jsx("h1", { children: "アカウントを復旧する" }),
    jsxs("div", { style: { ...panelStyle, display: "grid", gap: "1rem" }, children: [
      jsx("a", { href: returnTo === "/" ? "/recover/qr" : `/recover/qr?${new URLSearchParams({ return: returnTo })}`, children: "リカバリー用のQRから復元する" }),
      jsx("button", { type: "button", style: primaryButton(false), onClick: () => setContact(true), children: "管理者に連絡する" })
    ] }),
    contact && jsxs("section", { style: panelStyle, "aria-live": "polite", children: [
      jsx("h2", { children: "管理者への連絡" }),
      jsx("p", { children: "利用しているサービスの管理者に、アカウントを復旧したいことをお伝えください。" }),
      jsx("p", { children: "本人確認後に管理者から届く復旧リンクを開き、新しいパスキーを登録してください。" })
    ] }),
    jsx("p", { children: jsx("a", { href: returnTo === "/" ? "/login" : returnTo, children: "ログインに戻る" }) })
  ] });
}
export {
  RecoveryEntryPage
};

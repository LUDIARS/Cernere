import { jsx, jsxs } from "/vendor/jsx.js";
import { bodyTextStyle, pageStyle, panelStyle, panelTitleStyle, primaryButton, secondaryButton } from "../../components/security/panel-styles.js";
import { readReturnPath, safeReturnPath, startUrl } from "../onboarding/onboarding-return.js";
import { crossDeviceLoginUrl, federateJoinUrl } from "./continue-links.js";
import { passkeyEnrollmentUrl } from "../../lib/passkey-enrollment.js";
function ContinueMenuPage() {
  const params = new URLSearchParams(window.location.search);
  const returnTo = readReturnPath(window.location.search);
  const loginPath = safeReturnPath(params.get("login") ?? `/login?${new URLSearchParams({ redirect: returnTo }).toString()}`);
  return jsxs("main", { style: pageStyle, children: [
    jsx("h1", { style: { fontSize: "1.4rem", fontWeight: 700 }, children: "パスキーでのログインが完了しませんでした" }),
    jsx("p", { style: bodyTextStyle, children: "この端末でどう続けるかを選んでください。" }),
    jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: "この端末にパスキーを登録する（おすすめ）" }),
      jsx("p", { style: bodyTextStyle, children: "スマホなどで今のアカウントにログインした後、この端末の Windows Hello や Touch ID にパスキーを追加します。次回からスマホを使わずに入れます。アカウントの連携はあとで設定できます。" }),
      jsx("button", { type: "button", onClick: () => window.location.assign(passkeyEnrollmentUrl(returnTo)), style: primaryButton(false), children: "この端末に登録する" })
    ] }),
    jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: "① ほかの端末のパスキーで入る" }),
      jsx("p", { style: bodyTextStyle, children: "スマホなど、パスキーのある端末で QR を読んで今回だけ入ります。ブラウザの「スマートフォンまたは別のデバイスを使用」を選んでください。 認証後にこの端末への登録を案内する場合があります。共用の端末では登録せずに進んでください。" }),
      jsx("button", { type: "button", onClick: () => window.location.assign(crossDeviceLoginUrl(loginPath)), style: primaryButton(false), children: "ほかの端末で入る" })
    ] }),
    jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: "② 端末を追加する" }),
      jsx("p", { style: bodyTextStyle, children: "いま使っている端末と QR でつなぎ、この端末用のパスキーを作ります。名前やサービスでの記録は、いま使っているアカウントと同じものが使われます。" }),
      jsx("button", { type: "button", onClick: () => window.location.assign(federateJoinUrl(returnTo)), style: primaryButton(false), children: "端末を追加する" })
    ] }),
    jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: "③ はじめて使う" }),
      jsx("p", { style: bodyTextStyle, children: "新しいアカウントを作ります。ほかの端末のアカウントとは別のものになります。" }),
      jsx("button", { type: "button", onClick: () => window.location.assign(startUrl(returnTo)), style: secondaryButton(false), children: "はじめて使う" })
    ] }),
    jsx("button", { type: "button", onClick: () => window.location.assign(loginPath), style: { ...secondaryButton(false), marginTop: "1rem" }, children: "ログインに戻る" })
  ] });
}
export {
  ContinueMenuPage
};

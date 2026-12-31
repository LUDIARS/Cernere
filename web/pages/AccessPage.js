import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { useCallback, useEffect, useState } from "/vendor/react.js";
import { Link } from "/vendor/router.js";
import {
  bodyTextStyle,
  inputStyle,
  messageStyle,
  pageStyle,
  panelStyle,
  panelTitleStyle,
  primaryButton,
  secondaryButton
} from "../components/security/panel-styles.js";
import { useAuth } from "../contexts/AuthContext.js";
import { safeReturnPath } from "./onboarding/onboarding-return.js";
import { userAccess } from "../lib/user-access-api.js";
const MAX_PURPOSE = 500;
function AccessPage() {
  const { wsConnected } = useAuth();
  const [access, setAccess] = useState(null);
  const [purpose, setPurpose] = useState("");
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const returnTo = new URLSearchParams(window.location.search).get("return");
  const load = useCallback(async () => setAccess(await userAccess.status()), []);
  useEffect(() => {
    if (wsConnected) void load().catch((e) => setError(e.message));
  }, [wsConnected, load]);
  const run = async (fn) => {
    setBusy(true);
    setError("");
    try {
      await fn();
      await load();
    } catch (e) {
      setError(e.message);
    } finally {
      setBusy(false);
    }
  };
  const openRequest = access?.request?.state === "open" ? access.request : null;
  return jsxs("main", { style: pageStyle, children: [
    jsx("h1", { style: { fontSize: "1.4rem", fontWeight: 700 }, children: "利用の許可" }),
    error && jsx("div", { role: "alert", style: messageStyle(true), children: error }),
    !access && jsx("p", { style: bodyTextStyle, children: "読み込み中…" }),
    access?.status === "active" && jsxs("div", { style: panelStyle, children: [
      jsx("p", { style: bodyTextStyle, children: "✓ 利用が許可されています。" }),
      returnTo && jsx("a", { href: safeReturnPath(returnTo), style: { ...primaryButton(false), display: "inline-block", textDecoration: "none" }, children: "元の画面に戻る" })
    ] }),
    access?.status === "locked" && jsx("div", { style: { ...panelStyle, borderColor: "var(--red)" }, children: jsx("p", { style: bodyTextStyle, children: "このアカウントは停止されています。心当たりがない場合は運用者に連絡してください。" }) }),
    access?.status === "pending" && jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: "管理者の許可を待っています" }),
      jsxs("p", { style: bodyTextStyle, children: [
        "許可されるまでは、自分の ",
        jsx(Link, { to: "/profile", children: "自分のデータ" }),
        "・",
        jsx(Link, { to: "/devices", children: "端末とログイン (パスキーとリカバリー QR・通知)" }),
        "・",
        jsx(Link, { to: "/devices", children: "端末" }),
        " だけが使えます。他のサービスへのログインや、他の人の情報の閲覧は、許可された後にできるようになります。"
      ] }),
      openRequest ? jsxs(Fragment, { children: [
        jsxs("p", { style: bodyTextStyle, children: [
          new Date(openRequest.createdAt).toLocaleString(),
          " に申請しました。管理者が確認するまでお待ちください。"
        ] }),
        jsx("p", { style: { ...bodyTextStyle, whiteSpace: "pre-wrap", color: "var(--text)" }, children: openRequest.purpose }),
        jsx("button", { type: "button", disabled: busy, style: secondaryButton(busy), onClick: () => {
          void run(() => userAccess.withdraw());
        }, children: "申請を取り下げる" })
      ] }) : jsxs(Fragment, { children: [
        jsxs("p", { style: bodyTextStyle, children: [
          "どのサービスを、何のために使いたいかを書いて申請してください。管理者は別の連絡手段であなたを確かめることがあります。",
          access.request && access.request.state !== "open" && ` (前回の申請: ${access.request.state})`
        ] }),
        jsx(
          "textarea",
          {
            value: purpose,
            maxLength: MAX_PURPOSE,
            rows: 4,
            onChange: (e) => setPurpose(e.target.value),
            placeholder: "例: ○○ 授業で Actio と Memoria を使うため (担当: △△)",
            style: { ...inputStyle, resize: "vertical" }
          }
        ),
        jsx(
          "button",
          {
            type: "button",
            disabled: busy || !purpose.trim(),
            style: { ...primaryButton(busy || !purpose.trim()), marginTop: "0.75rem" },
            onClick: () => {
              void run(() => userAccess.apply(purpose.trim()));
            },
            children: "利用を申請する"
          }
        )
      ] })
    ] })
  ] });
}
export {
  AccessPage
};

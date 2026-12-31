import { jsx, jsxs } from "/vendor/jsx.js";
import { useEffect, useState } from "/vendor/react.js";
import { Link } from "/vendor/router.js";
import { bodyTextStyle, pageStyle, panelStyle, primaryButton, secondaryButton } from "../components/security/panel-styles.js";
import { pairing } from "../lib/passkey-account-api.js";
function readToken() {
  return new URLSearchParams(window.location.hash.slice(1)).get("t") ?? "";
}
function DeviceRegisterPage() {
  const [token] = useState(readToken);
  const [phase, setPhase] = useState("loading");
  const [begin, setBegin] = useState(null);
  const [matchCode, setMatchCode] = useState("");
  const [error, setError] = useState("");
  useEffect(() => {
    window.history.replaceState({}, "", window.location.pathname);
    if (!token) {
      setError("QR コードの読み取り結果が見つかりません。元の端末で QR を出し直して、もう一度読み取ってください。");
      setPhase("error");
      return;
    }
    pairing.registerBegin(token).then((b) => {
      setBegin(b);
      setPhase("consent");
    }).catch((e) => {
      setError(e.message);
      setPhase("error");
    });
  }, [token]);
  const register = async () => {
    if (!begin) return;
    setPhase("registering");
    try {
      const result = await pairing.registerFinish(begin);
      setMatchCode(result.matchCode);
      setPhase("waiting");
    } catch (e) {
      setError(e.message);
      setPhase("error");
    }
  };
  return jsxs("main", { style: pageStyle, children: [
    jsx("h1", { style: { fontSize: "1.4rem", fontWeight: 700 }, children: "この端末を追加する" }),
    phase === "loading" && jsx("p", { style: bodyTextStyle, children: "確認しています…" }),
    phase === "consent" && begin && jsxs("div", { style: panelStyle, children: [
      jsxs("p", { style: { ...bodyTextStyle, color: "var(--text)" }, children: [
        jsx("strong", { children: begin.account.label }),
        " のアカウントに、この端末のパスキーを追加します。"
      ] }),
      jsx("p", { style: bodyTextStyle, children: "自分のアカウントでなければ、追加しないでください。他人から「ログインのためにこの QR を読んで」と頼まれた場合は、相手のアカウントに入ってしまいます。" }),
      jsxs("div", { style: { display: "flex", gap: "0.5rem" }, children: [
        jsx("button", { type: "button", onClick: () => {
          void register();
        }, style: primaryButton(false), children: "パスキーを作って追加する" }),
        jsx("button", { type: "button", onClick: () => setPhase("declined"), style: secondaryButton(false), children: "やめる" })
      ] })
    ] }),
    phase === "registering" && jsx("p", { style: bodyTextStyle, children: "この端末の生体認証または PIN で確認してください…" }),
    phase === "waiting" && jsxs("div", { style: panelStyle, children: [
      jsx("p", { style: bodyTextStyle, children: "元の端末で、次の番号を入力して承認してください。" }),
      jsx("p", { style: { fontSize: "2.5rem", fontFamily: "monospace", letterSpacing: "0.3em", textAlign: "center", margin: "1rem 0" }, children: matchCode }),
      jsx("p", { style: bodyTextStyle, children: "承認されたら、下のボタンからこの端末のパスキーでログインできます。番号を他人に伝えないでください。" }),
      jsx(Link, { to: "/login", style: { ...primaryButton(false), display: "inline-block", textDecoration: "none" }, children: "ログインへ" })
    ] }),
    phase === "declined" && jsx("p", { style: bodyTextStyle, children: "追加しませんでした。この画面は閉じてかまいません。" }),
    phase === "error" && jsx("p", { role: "alert", style: { color: "var(--red)" }, children: error })
  ] });
}
export {
  DeviceRegisterPage
};

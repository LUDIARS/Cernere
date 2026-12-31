import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { useEffect, useState } from "/vendor/react.js";
import { Link } from "/vendor/router.js";
import { startRegistration } from "../lib/webauthn.js";
import { RecoveryEntryPage } from "./RecoveryEntryPage.js";
function PasskeyRecoveryPage() {
  const [operatorLink] = useState(() => new URLSearchParams(window.location.hash.slice(1)).has("token"));
  return operatorLink ? jsx(OperatorRecovery, {}) : jsx(RecoveryEntryPage, {});
}
function OperatorRecovery() {
  const [token, setToken] = useState(() => new URLSearchParams(window.location.hash.slice(1)).get("token") ?? "");
  const [busy, setBusy] = useState(false), [done, setDone] = useState(false), [error, setError] = useState("");
  useEffect(() => {
    window.history.replaceState({}, "", window.location.pathname);
  }, []);
  async function recover() {
    setBusy(true);
    setError("");
    async function request(action, body) {
      const response = await fetch(
        "/api/auth/passkey/" + action,
        { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body), signal: AbortSignal.timeout(15e3) }
      );
      const data = await response.json();
      if (!response.ok) throw new Error(data.error ?? "回復に失敗しました。管理者へご連絡ください。");
      return data;
    }
    try {
      const begin = await request("recovery-begin", { token });
      const response = await startRegistration({ optionsJSON: begin.options });
      await request("recovery-finish", { token, ceremonyId: begin.ceremonyId, response });
      setToken("");
      setDone(true);
    } catch (e) {
      setError(e instanceof Error ? e.message : "回復に失敗しました。");
    } finally {
      setBusy(false);
    }
  }
  return jsxs("main", { style: { maxWidth: "36rem", margin: "3rem auto", padding: "1rem" }, children: [
    jsx("h1", { children: "パスキーの回復" }),
    done ? jsxs(Fragment, { children: [
      jsx("p", { children: "新しいパスキーを登録し、以前のセッションを失効しました。新しいパスキーでログインしてください。" }),
      jsx(Link, { to: "/login", children: "ログインへ" })
    ] }) : jsxs(Fragment, { children: [
      jsx("p", { children: "管理者が本人確認後に発行した回復用トークンを使います。登録が完了すると、管理者が指定した古いパスキーと、以前のログインセッションが失効します。" }),
      jsxs("label", { children: [
        "回復用トークン",
        jsx("input", { type: "password", autoComplete: "off", value: token, onChange: (e) => setToken(e.target.value), disabled: busy })
      ] }),
      jsx("button", { onClick: () => void recover(), disabled: busy || !token, children: "新しいパスキーを登録" }),
      error && jsx("p", { role: "alert", children: error })
    ] })
  ] });
}
export {
  PasskeyRecoveryPage
};

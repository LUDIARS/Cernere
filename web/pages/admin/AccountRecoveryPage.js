import { jsx, jsxs } from "/vendor/jsx.js";
import { useState } from "/vendor/react.js";
import { useAuth } from "../../contexts/AuthContext.js";
import { wsClient } from "../../lib/ws-client.js";
function AccountRecoveryPage() {
  const { user, wsConnected } = useAuth();
  const [userId, setUserId] = useState(""), [error, setError] = useState("");
  const [confirmed, setConfirmed] = useState(false), [busy, setBusy] = useState(false);
  const [grant, setGrant] = useState(null);
  if (user?.role !== "admin") return jsx("p", { children: "管理者のみ利用できます。" });
  async function issue() {
    setBusy(true);
    setError("");
    setGrant(null);
    try {
      setGrant(await wsClient.sendCommand("account_recovery", "issue", { userId, revokeAllExistingPasskeys: true }));
    } catch (e) {
      setError(e instanceof Error ? e.message : "発行に失敗しました。");
    } finally {
      setBusy(false);
    }
  }
  async function revoke() {
    if (!grant) return;
    setBusy(true);
    setError("");
    try {
      await wsClient.sendCommand("account_recovery", "revoke", { grantId: grant.grantId });
      setGrant(null);
    } catch (e) {
      setError(e instanceof Error ? e.message : "取り消しに失敗しました。");
    } finally {
      setBusy(false);
    }
  }
  return jsxs("section", { children: [
    jsx("h1", { children: "アカウントの回復" }),
    jsx("p", { children: "別の窓口で本人確認を完了した利用者に、15 分間有効な回復リンクを発行します。回復が完了すると既存の全パスキーとログインセッションが失効します。" }),
    jsxs("label", { children: [
      "対象ユーザー ID",
      jsx("input", { value: userId, onChange: (e) => {
        setUserId(e.target.value);
        setConfirmed(false);
      }, disabled: busy })
    ] }),
    jsxs("label", { children: [
      jsx("input", { type: "checkbox", checked: confirmed, onChange: (e) => setConfirmed(e.target.checked), disabled: busy }),
      "本人確認と失効範囲の確認を完了しました"
    ] }),
    jsx("button", { onClick: () => void issue(), disabled: busy || !confirmed || !wsConnected || !userId, children: "再認証して回復リンクを発行" }),
    error && jsx("p", { role: "alert", children: error }),
    grant && jsxs("div", { children: [
      jsx("p", { children: "このリンクは再表示できません。本人確認を行った窓口から対象者へ渡してください。" }),
      jsxs("label", { children: [
        "回復リンク",
        jsx("input", { readOnly: true, value: window.location.origin + "/recover#token=" + encodeURIComponent(grant.token), onFocus: (e) => e.target.select() })
      ] }),
      jsxs("p", { children: [
        "期限: ",
        new Date(grant.expiresAt).toLocaleString()
      ] }),
      jsx("button", { onClick: () => void revoke(), disabled: busy || !wsConnected, children: "再認証して発行を取り消す" })
    ] })
  ] });
}
export {
  AccountRecoveryPage
};

import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { useCallback, useEffect, useState } from "/vendor/react.js";
import { Navigate } from "/vendor/router.js";
import { useAuth } from "../../contexts/AuthContext.js";
import { wsClient } from "../../lib/ws-client.js";
import { ConnectionForm } from "./enterprise/ConnectionForm.js";
import { IdentityForm } from "./enterprise/IdentityForm.js";
import { SuggestionList } from "./enterprise/SuggestionList.js";
function EnterpriseConnectionsPage() {
  const { user, wsConnected } = useAuth();
  const [configuration, setConfiguration] = useState(null);
  const [selected, setSelected] = useState("");
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const [notice, setNotice] = useState("");
  const isAdmin = user?.role === "admin";
  const reload = useCallback(async () => {
    const result = await wsClient.sendCommand("enterprise", "list");
    setConfiguration(result);
  }, []);
  useEffect(() => {
    if (!wsConnected || !isAdmin) return;
    void reload().catch((e) => setError(e instanceof Error ? e.message : "読み込みに失敗しました"));
  }, [wsConnected, isAdmin, reload]);
  const save = async (action, payload) => {
    setBusy(true);
    setError("");
    setNotice("");
    try {
      await wsClient.sendCommand("enterprise", action, payload);
      setNotice("保存しました。変更前の企業セッションは利用できません。");
      setSelected(String(payload.projectKey));
      await reload();
    } catch (e) {
      setError(e instanceof Error ? e.message : "保存に失敗しました");
    } finally {
      setBusy(false);
    }
  };
  if (user && !isAdmin) return jsx(Navigate, { to: "/", replace: true });
  const connection = configuration?.connections.find((item) => item.projectKey === selected);
  return jsxs("main", { style: { padding: "1.5rem", width: "100%", maxWidth: "1000px", margin: "0 auto", overflow: "auto", boxSizing: "border-box" }, children: [
    jsx("h2", { children: "Cloudflare 企業認証" }),
    jsx("p", { children: "Cr で本人確認と MFA を行い、Cloudflare Access で企業アプリへの入口を制御します。企業セッションの権限は選択した組織とプロジェクトに限定されます。" }),
    error && jsx("p", { role: "alert", style: { color: "var(--red)" }, children: error }),
    notice && jsx("p", { role: "status", children: notice }),
    !wsConnected && jsx("p", { role: "status", children: "接続待ちです。" }),
    jsx("button", { disabled: busy || !wsConnected, onClick: () => void reload().catch((e) => setError(e instanceof Error ? e.message : "読み込みに失敗しました")), children: "一覧を再読み込み" }),
    configuration && jsxs(Fragment, { children: [
      jsxs("label", { style: { display: "block", margin: "1rem 0" }, children: [
        "接続 ",
        jsxs("select", { disabled: busy, value: selected, onChange: (e) => {
          setSelected(e.target.value);
          setNotice("");
        }, children: [
          jsx("option", { value: "", children: "新規登録" }),
          configuration.connections.map((item) => jsxs("option", { value: item.projectKey, children: [
            item.projectKey,
            " — ",
            item.isActive ? "有効" : "無効"
          ] }, item.projectKey))
        ] })
      ] }),
      jsx(ConnectionForm, { connection, configuration, busy: busy || !wsConnected, save }, connection?.revision ?? "new"),
      connection && jsx(SuggestionList, { connection, configuration, busy: busy || !wsConnected, save }),
      connection && jsx(IdentityForm, { connection, configuration, busy: busy || !wsConnected, save }, connection.revision)
    ] })
  ] });
}
export {
  EnterpriseConnectionsPage
};

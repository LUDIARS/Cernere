import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { useState, useEffect, useCallback } from "/vendor/react.js";
import { Navigate } from "/vendor/router.js";
import { useAuth } from "../../contexts/AuthContext.js";
import { wsClient } from "../../lib/ws-client.js";
import { useIsMobile } from "../../hooks/useIsMobile.js";
const ALL_SCOPES = ["openid", "email", "profile"];
const card = {
  padding: "1rem",
  background: "var(--bg-surface)",
  border: "1px solid var(--border)",
  borderRadius: "6px"
};
const btn = {
  padding: "0.3rem 0.75rem",
  fontSize: "0.8rem",
  borderRadius: "4px",
  border: "1px solid var(--border)",
  background: "transparent",
  color: "var(--text)",
  cursor: "pointer"
};
const dangerBtn = {
  ...btn,
  border: "1px solid var(--red, #f85149)",
  color: "var(--red, #f85149)"
};
function OidcClientsPage() {
  const { user, wsConnected } = useAuth();
  const isAdmin = user?.role === "admin";
  const isMobile = useIsMobile();
  const [clients, setClients] = useState([]);
  const [keyStatus, setKeyStatus] = useState(null);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState(null);
  const [secret, setSecret] = useState(null);
  const [showRegister, setShowRegister] = useState(false);
  const [name, setName] = useState("");
  const [redirectText, setRedirectText] = useState("");
  const [scopes, setScopes] = useState([...ALL_SCOPES]);
  const [editing, setEditing] = useState(null);
  const [editText, setEditText] = useState("");
  const fetchAll = useCallback(async (silent = false) => {
    try {
      if (!silent) setLoading(true);
      if (!silent) setError(null);
      const [list, status] = await Promise.all([
        wsClient.sendCommand("oidc_client", "list"),
        wsClient.sendCommand("oidc_keys", "status").catch(() => null)
      ]);
      setClients((prev) => JSON.stringify(prev) === JSON.stringify(list) ? prev : list);
      if (status) setKeyStatus((prev) => JSON.stringify(prev) === JSON.stringify(status) ? prev : status);
    } catch (err) {
      if (!silent) setError(err.message);
    } finally {
      if (!silent) setLoading(false);
    }
  }, []);
  useEffect(() => {
    if (!wsConnected || !isAdmin) return;
    fetchAll();
  }, [wsConnected, isAdmin, fetchAll]);
  if (user && !isAdmin) return jsx(Navigate, { to: "/", replace: true });
  const parseRedirects = (text) => text.split(/[\n,]/).map((s) => s.trim()).filter(Boolean);
  const toggleScope = (s) => {
    if (s === "openid") return;
    setScopes((prev) => prev.includes(s) ? prev.filter((x) => x !== s) : [...prev, s]);
  };
  const resetRegisterForm = () => {
    setName("");
    setRedirectText("");
    setScopes([...ALL_SCOPES]);
  };
  const handleRegister = async () => {
    setError(null);
    try {
      const redirectUris = parseRedirects(redirectText);
      if (!name.trim()) throw new Error("name is required");
      if (redirectUris.length === 0) throw new Error("at least one redirect_uri is required");
      const result = await wsClient.sendCommand(
        "oidc_client",
        "register",
        { name: name.trim(), redirectUris, scopes }
      );
      setSecret({
        clientId: result.client.clientId,
        name: result.client.name,
        clientSecret: result.clientSecret,
        kind: "register"
      });
      setShowRegister(false);
      resetRegisterForm();
      fetchAll();
    } catch (err) {
      setError(err.message);
    }
  };
  const handleRotate = async (c) => {
    if (!confirm(`"${c.name}" の client_secret を再発行しますか？
旧 secret を使う RP は接続できなくなります。`)) return;
    setError(null);
    try {
      const result = await wsClient.sendCommand(
        "oidc_client",
        "rotate_secret",
        { clientId: c.clientId }
      );
      setSecret({ clientId: c.clientId, name: c.name, clientSecret: result.clientSecret, kind: "rotate" });
      fetchAll();
    } catch (err) {
      setError(err.message);
    }
  };
  const handleToggleActive = async (c) => {
    setError(null);
    try {
      await wsClient.sendCommand("oidc_client", c.isActive ? "disable" : "enable", { clientId: c.clientId });
      fetchAll();
    } catch (err) {
      setError(err.message);
    }
  };
  const startEdit = (c) => {
    setEditing(c.clientId);
    setEditText(c.redirectUris.join("\n"));
    setError(null);
  };
  const handleSaveRedirects = async (clientId) => {
    setError(null);
    try {
      const redirectUris = parseRedirects(editText);
      await wsClient.sendCommand("oidc_client", "update_redirect_uris", { clientId, redirectUris });
      setEditing(null);
      fetchAll();
    } catch (err) {
      setError(err.message);
    }
  };
  return jsx("div", { style: { height: "100%", width: "100%", overflow: "auto" }, children: jsxs("div", { style: { padding: isMobile ? "1rem" : "1.5rem", width: "100%", minWidth: 0, maxWidth: "1100px", margin: "0 auto" }, children: [
    jsxs("div", { style: { display: "flex", justifyContent: "space-between", alignItems: "center", marginBottom: "1rem" }, children: [
      jsxs("div", { children: [
        jsx("h2", { style: { fontSize: "1.25rem", fontWeight: 600, margin: 0 }, children: "OIDC クライアント" }),
        jsx("div", { style: { fontSize: "0.8rem", color: "var(--text-muted)", marginTop: "0.25rem" }, children: "Cernere を IdP とする Relying Party (Cloudflare Access 等) の登録・管理" })
      ] }),
      jsx("button", { onClick: () => {
        setShowRegister(!showRegister);
        setError(null);
      }, style: btn, children: showRegister ? "Cancel" : "+ 登録" })
    ] }),
    error && jsx("div", { style: { padding: "0.5rem 0.75rem", marginBottom: "1rem", borderRadius: "4px", background: "rgba(248,81,73,0.1)", border: "1px solid var(--red, #f85149)", fontSize: "0.85rem", color: "var(--red)" }, children: error }),
    secret && jsxs("div", { style: { padding: "0.75rem", marginBottom: "1rem", borderRadius: "4px", background: "rgba(46,160,67,0.1)", border: "1px solid var(--green, #2ea043)", fontSize: "0.85rem" }, children: [
      jsx("strong", { children: secret.kind === "register" ? `"${secret.name}" を登録しました` : `"${secret.name}" の secret を再発行しました` }),
      jsxs("div", { style: { marginTop: "0.5rem", fontFamily: "monospace", fontSize: "0.8rem", wordBreak: "break-all" }, children: [
        "Client ID: ",
        secret.clientId,
        jsx("br", {}),
        "Client Secret: ",
        secret.clientSecret
      ] }),
      jsxs("div", { style: { display: "flex", gap: "0.5rem", alignItems: "center", marginTop: "0.5rem" }, children: [
        jsx("span", { style: { fontSize: "0.75rem", color: "var(--text-muted)" }, children: "secret はこの画面でしか表示されません。 今すぐ控えてください。" }),
        jsx("button", { onClick: () => navigator.clipboard?.writeText(secret.clientSecret), style: { ...btn, fontSize: "0.7rem", padding: "0.15rem 0.5rem" }, children: "copy" }),
        jsx("button", { onClick: () => setSecret(null), style: { ...btn, fontSize: "0.7rem", padding: "0.15rem 0.5rem" }, children: "閉じる" })
      ] })
    ] }),
    showRegister && jsxs("div", { style: { ...card, marginBottom: "1.5rem" }, children: [
      jsx("h3", { style: { fontSize: "0.9rem", fontWeight: 600, marginBottom: "0.75rem" }, children: "RP を登録" }),
      jsx("label", { style: { display: "block", fontSize: "0.75rem", color: "var(--text-muted)", marginBottom: "0.3rem" }, children: "名前" }),
      jsx(
        "input",
        {
          value: name,
          onChange: (e) => setName(e.target.value),
          placeholder: "Cloudflare Access",
          style: { width: "100%", padding: "0.4rem 0.5rem", fontSize: "0.85rem", borderRadius: "4px", border: "1px solid var(--border)", background: "var(--bg)", color: "var(--text)", boxSizing: "border-box", marginBottom: "0.75rem" }
        }
      ),
      jsx("label", { style: { display: "block", fontSize: "0.75rem", color: "var(--text-muted)", marginBottom: "0.3rem" }, children: "Redirect URI (1 行 1 件、 完全一致)" }),
      jsx(
        "textarea",
        {
          value: redirectText,
          onChange: (e) => setRedirectText(e.target.value),
          placeholder: "https://<team>.cloudflareaccess.com/cdn-cgi/access/callback",
          style: { width: "100%", minHeight: "80px", padding: "0.5rem", fontFamily: "monospace", fontSize: "0.8rem", borderRadius: "4px", border: "1px solid var(--border)", background: "var(--bg)", color: "var(--text)", boxSizing: "border-box", resize: "vertical", marginBottom: "0.75rem" }
        }
      ),
      jsx("label", { style: { display: "block", fontSize: "0.75rem", color: "var(--text-muted)", marginBottom: "0.3rem" }, children: "Scopes" }),
      jsx("div", { style: { display: "flex", gap: "1rem", marginBottom: "0.75rem", flexWrap: "wrap" }, children: ALL_SCOPES.map((s) => jsxs("label", { style: { display: "flex", alignItems: "center", gap: "0.3rem", fontSize: "0.8rem", color: s === "openid" ? "var(--text-muted)" : "var(--text)" }, children: [
        jsx("input", { type: "checkbox", checked: scopes.includes(s), disabled: s === "openid", onChange: () => toggleScope(s) }),
        s,
        s === "openid" ? " (必須)" : ""
      ] }, s)) }),
      jsx("button", { className: "primary", onClick: handleRegister, children: "登録" })
    ] }),
    keyStatus && jsxs("div", { style: { ...card, marginBottom: "1.5rem" }, children: [
      jsx("h3", { style: { fontSize: "0.9rem", fontWeight: 600, marginBottom: "0.5rem" }, children: "署名鍵 (JWKS)" }),
      !keyStatus.enabled ? jsxs("p", { style: { fontSize: "0.8rem", color: "var(--text-muted)", margin: 0 }, children: [
        "OIDC は無効です (",
        jsx("code", { children: "CERNERE_OIDC_PRIVATE_KEY" }),
        " 未設定)。"
      ] }) : jsxs(Fragment, { children: [
        jsxs("div", { style: { fontSize: "0.8rem", marginBottom: "0.5rem" }, children: [
          "現行署名鍵: ",
          jsx("code", { children: keyStatus.activeKid })
        ] }),
        jsx("div", { style: { display: "flex", gap: "0.5rem", flexWrap: "wrap" }, children: keyStatus.keys.map((k) => jsxs("span", { title: k.current ? "新規 id_token を署名している現行鍵" : "検証専用の旧鍵 (ローテーション中)", style: {
          fontSize: "0.7rem",
          padding: "0.15rem 0.5rem",
          borderRadius: "3px",
          border: "1px solid var(--border)",
          background: k.current ? "var(--green, #2ea043)" : "transparent",
          color: k.current ? "#fff" : "var(--text-muted)"
        }, children: [
          k.kid,
          k.current ? " (current)" : " (previous)"
        ] }, k.kid)) }),
        jsxs("div", { style: { fontSize: "0.7rem", color: "var(--text-muted)", marginTop: "0.5rem" }, children: [
          "鍵ローテーション手順は ",
          jsx("code", { children: "spec/setup/oidc-provider.md §5" }),
          "。 鍵は env / Excubitor Vault で管理します。"
        ] })
      ] })
    ] }),
    loading ? jsx("p", { style: { color: "var(--text-muted)", fontSize: "0.85rem" }, children: "Loading..." }) : clients.length === 0 ? jsx("p", { style: { color: "var(--text-muted)", fontSize: "0.85rem" }, children: "RP は未登録です。「+ 登録」から追加してください。" }) : jsx("div", { style: { display: "grid", gap: "0.75rem" }, children: clients.map((c) => jsxs("div", { style: card, children: [
      jsxs("div", { style: { display: "flex", justifyContent: "space-between", alignItems: "flex-start", gap: "0.5rem", flexWrap: "wrap" }, children: [
        jsxs("div", { style: { minWidth: 0 }, children: [
          jsxs("div", { style: { display: "flex", alignItems: "center", gap: "0.5rem" }, children: [
            jsx("span", { style: { fontSize: "0.95rem", fontWeight: 600 }, children: c.name }),
            jsx("span", { style: {
              fontSize: "0.65rem",
              padding: "0.1rem 0.4rem",
              borderRadius: "2px",
              background: c.isActive ? "var(--green, #2ea043)" : "var(--red, #f85149)",
              color: "#fff"
            }, children: c.isActive ? "active" : "disabled" })
          ] }),
          jsx("div", { style: { fontSize: "0.72rem", color: "var(--text-muted)", marginTop: "0.25rem", fontFamily: "monospace", wordBreak: "break-all" }, children: c.clientId })
        ] }),
        jsxs("div", { style: { display: "flex", gap: "0.4rem", flexShrink: 0, flexWrap: "wrap" }, children: [
          jsx("button", { onClick: () => startEdit(c), style: btn, children: "redirect 編集" }),
          jsx("button", { onClick: () => handleRotate(c), style: btn, children: "secret 再発行" }),
          jsx("button", { onClick: () => handleToggleActive(c), style: c.isActive ? dangerBtn : btn, children: c.isActive ? "無効化" : "有効化" })
        ] })
      ] }),
      jsxs("div", { style: { marginTop: "0.6rem", fontSize: "0.78rem" }, children: [
        jsxs("div", { style: { color: "var(--text-muted)", marginBottom: "0.2rem" }, children: [
          "Scopes: ",
          c.scopes.join(" ")
        ] }),
        editing === c.clientId ? jsxs("div", { style: { marginTop: "0.4rem" }, children: [
          jsx(
            "textarea",
            {
              value: editText,
              onChange: (e) => setEditText(e.target.value),
              style: { width: "100%", minHeight: "70px", padding: "0.4rem", fontFamily: "monospace", fontSize: "0.78rem", borderRadius: "4px", border: "1px solid var(--border)", background: "var(--bg)", color: "var(--text)", boxSizing: "border-box", resize: "vertical" }
            }
          ),
          jsxs("div", { style: { display: "flex", gap: "0.5rem", marginTop: "0.4rem" }, children: [
            jsx("button", { className: "primary", onClick: () => handleSaveRedirects(c.clientId), children: "保存" }),
            jsx("button", { onClick: () => setEditing(null), style: btn, children: "キャンセル" })
          ] })
        ] }) : jsxs("div", { style: { color: "var(--text-muted)" }, children: [
          "Redirect URIs:",
          jsx("ul", { style: { margin: "0.2rem 0 0", paddingLeft: "1.1rem", fontFamily: "monospace", wordBreak: "break-all" }, children: c.redirectUris.map((u) => jsx("li", { children: u }, u)) })
        ] })
      ] }),
      jsxs("div", { style: { marginTop: "0.5rem", fontSize: "0.7rem", color: "var(--text-muted)" }, children: [
        "登録: ",
        new Date(c.createdAt).toLocaleString(),
        c.lastUsedAt && jsxs(Fragment, { children: [
          " · 最終利用: ",
          new Date(c.lastUsedAt).toLocaleString()
        ] })
      ] })
    ] }, c.clientId)) })
  ] }) });
}
export {
  OidcClientsPage
};

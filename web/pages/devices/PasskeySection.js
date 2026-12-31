import { jsx, jsxs } from "/vendor/jsx.js";
import { useState, useEffect, useCallback } from "/vendor/react.js";
import { auth as authApi } from "../../lib/api.js";
function PasskeySection() {
  const [items, setItems] = useState([]);
  const [loading, setLoading] = useState(true);
  const [adding, setAdding] = useState(false);
  const [msg, setMsg] = useState("");
  const refresh = useCallback(async () => {
    try {
      const r = await authApi.passkeyList();
      setItems(r.items);
    } catch (e) {
      console.error("[passkey] list failed", e);
    } finally {
      setLoading(false);
    }
  }, []);
  useEffect(() => {
    void refresh();
  }, [refresh]);
  const handleAdd = async () => {
    setAdding(true);
    setMsg("");
    try {
      const nickname = window.prompt("このパスキーのニックネーム (例: iPhone 15 / Yubikey 5C)") ?? "";
      await authApi.passkeyRegister(nickname || void 0);
      setMsg("✓ パスキーを登録しました");
      await refresh();
    } catch (e) {
      setMsg(`⚠ ${e.message}`);
    } finally {
      setAdding(false);
    }
  };
  const handleDelete = async (entry) => {
    if (!window.confirm(`「${entry.nickname || entry.credentialId.slice(0, 12)}…」 を削除しますか?`)) return;
    try {
      await authApi.passkeyDelete(entry.id);
      await refresh();
    } catch (e) {
      setMsg(`⚠ 削除失敗: ${e.message}`);
    }
  };
  return jsxs(
    "div",
    {
      style: {
        background: "var(--bg-surface-2)",
        border: "1px solid var(--border)",
        borderRadius: "var(--radius)",
        padding: "1.5rem",
        marginTop: "1rem"
      },
      children: [
        jsx("h2", { style: { fontSize: "1rem", fontWeight: 600, marginBottom: "0.5rem", color: "var(--text-muted)" }, children: "🔐 パスキー (WebAuthn)" }),
        jsx("p", { style: { fontSize: "0.85rem", color: "var(--text-muted)", lineHeight: 1.7, marginBottom: "0.75rem" }, children: "Face ID / Touch ID / Windows Hello / Android 生体認証 / 物理セキュリティキー (YubiKey 等) で パスワードなしログインできます。 端末ごとに 1 件追加してください。" }),
        msg && jsx("div", { style: { fontSize: "0.8rem", margin: "0.5rem 0", color: msg.startsWith("⚠") ? "var(--red)" : "var(--green)" }, children: msg }),
        jsx(
          "button",
          {
            type: "button",
            onClick: handleAdd,
            disabled: adding,
            style: {
              fontSize: "0.85rem",
              padding: "0.4rem 1rem",
              borderRadius: "var(--radius)",
              border: "1px solid var(--accent)",
              background: "var(--accent)",
              color: "#fff",
              cursor: adding ? "not-allowed" : "pointer",
              marginBottom: "0.75rem"
            },
            children: adding ? "登録中…" : "+ パスキーを追加"
          }
        ),
        loading ? jsx("p", { style: { fontSize: "0.85rem", color: "var(--text-muted)" }, children: "読み込み中…" }) : items.length === 0 ? jsx("p", { style: { fontSize: "0.85rem", color: "var(--text-muted)" }, children: "まだ登録されたパスキーはありません。" }) : jsx("ul", { style: { listStyle: "none", padding: 0, margin: 0 }, children: items.map((it) => jsxs(
          "li",
          {
            style: {
              display: "flex",
              alignItems: "center",
              gap: "0.75rem",
              padding: "0.5rem 0",
              borderBottom: "1px solid var(--border)",
              fontSize: "0.85rem"
            },
            children: [
              jsxs("div", { style: { flex: 1, minWidth: 0 }, children: [
                jsxs("div", { style: { fontWeight: 600 }, children: [
                  it.nickname || `passkey ${it.credentialId.slice(0, 8)}…`,
                  it.backedUp && jsx("span", { style: { marginLeft: 8, fontSize: "0.7rem", color: "var(--green)" }, children: "同期" }),
                  it.deviceType === "singleDevice" && jsx("span", { style: { marginLeft: 8, fontSize: "0.7rem", color: "var(--text-muted)" }, children: "端末固定" })
                ] }),
                jsxs("div", { style: { fontSize: "0.7rem", color: "var(--text-muted)" }, children: [
                  "追加 ",
                  new Date(it.createdAt).toLocaleString(),
                  it.lastUsedAt && ` · 最終使用 ${new Date(it.lastUsedAt).toLocaleString()}`
                ] })
              ] }),
              jsx(
                "button",
                {
                  type: "button",
                  onClick: () => handleDelete(it),
                  style: {
                    fontSize: "0.75rem",
                    padding: "0.25rem 0.6rem",
                    borderRadius: "var(--radius-sm)",
                    border: "1px solid var(--red)",
                    background: "transparent",
                    color: "var(--red)",
                    cursor: "pointer"
                  },
                  children: "削除"
                }
              )
            ]
          },
          it.id
        )) })
      ]
    }
  );
}
export {
  PasskeySection
};

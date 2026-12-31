import { jsx, jsxs } from "/vendor/jsx.js";
import { useState, useEffect, useCallback } from "/vendor/react.js";
import { auth as authApi } from "../lib/api.js";
function LinkedAccountsSection() {
  const [account, setAccount] = useState(null);
  const [message, setMessage] = useState("");
  const [linking, setLinking] = useState(null);
  const refresh = useCallback(async () => {
    try {
      setAccount(await authApi.me());
    } catch (error) {
      setMessage(`⚠ ${error.message}`);
    }
  }, []);
  useEffect(() => {
    void refresh();
  }, [refresh]);
  const unlink = async (provider) => {
    if (!window.confirm(`${provider} との連携を解除しますか?`)) return;
    try {
      await authApi.unlinkProvider(provider, account?.hasPasskey ?? false);
      setMessage("✓ 連携を解除しました");
      await refresh();
    } catch (error) {
      setMessage(`⚠ ${error.message}`);
    }
  };
  const link = async (provider) => {
    setLinking(provider);
    setMessage("");
    try {
      const authorizationUrl = await authApi.startLinkProvider(provider, account?.hasPasskey ?? false);
      window.location.assign(authorizationUrl);
    } catch (error) {
      setLinking(null);
      setMessage(`⚠ ${error.message}`);
    }
  };
  if (!account) return null;
  const loginMethodCount = Number(account.hasPassword) + Number(account.hasPasskey) + Number(account.hasGoogleAuth) + Number(account.hasGitHubAuth);
  const rows = [
    { key: "github", label: "GitHub", linked: !!account.hasGitHubAuth, detail: "GitHub アカウント" },
    { key: "google", label: "Google", linked: !!account.hasGoogleAuth, detail: "Google アカウント" },
    { key: "discord", label: "Discord", linked: !!account.hasDiscordAuth, detail: account.discordUsername ?? "Discord アカウント" }
  ];
  return jsxs("div", { style: { background: "var(--bg-surface-2)", border: "1px solid var(--border)", borderRadius: "var(--radius)", padding: "1.5rem", marginTop: "1rem" }, children: [
    jsx("h2", { style: { fontSize: "1rem", fontWeight: 600, marginBottom: "0.5rem", color: "var(--text-muted)" }, children: "🔗 連携アカウント" }),
    jsx("p", { style: { fontSize: "0.85rem", color: "var(--text-muted)", marginBottom: "0.75rem" }, children: "Discord は連携先サービスでの個人メンションと本人確認にだけ使用し、認可トークンは保存しません。" }),
    message && jsx("div", { style: { fontSize: "0.8rem", marginBottom: "0.5rem", color: message.startsWith("⚠") ? "var(--red)" : "var(--green)" }, children: message }),
    rows.map((row) => {
      const isLastLoginMethod = row.key !== "discord" && row.linked && loginMethodCount <= 1;
      return jsxs("div", { style: { display: "flex", alignItems: "center", gap: "0.75rem", padding: "0.5rem 0", borderTop: "1px solid var(--border)" }, children: [
        jsxs("div", { style: { flex: 1 }, children: [
          jsx("strong", { children: row.label }),
          jsx("div", { style: { fontSize: "0.75rem", color: "var(--text-muted)" }, children: row.linked ? `連携済み: ${row.detail}` : "未連携" })
        ] }),
        row.linked ? jsx("button", { type: "button", disabled: isLastLoginMethod, title: isLastLoginMethod ? "最後のログイン手段は解除できません" : void 0, onClick: () => {
          void unlink(row.key);
        }, children: "解除" }) : jsx("button", { type: "button", disabled: linking !== null, onClick: () => {
          void link(row.key);
        }, children: linking === row.key ? "移動中…" : "連携する" })
      ] }, row.key);
    }),
    loginMethodCount <= 1 && jsx("p", { style: { fontSize: "0.75rem", color: "var(--text-muted)", marginTop: "0.5rem" }, children: "最後のログイン手段は、アカウントに入れなくなるため解除できません。" })
  ] });
}
export {
  LinkedAccountsSection
};

import { jsx, jsxs } from "/vendor/jsx.js";
import { useCallback, useEffect, useState } from "/vendor/react.js";
import { Navigate } from "/vendor/router.js";
import { useAuth } from "../../contexts/AuthContext.js";
import { discordBotApi } from "../../lib/discord-bot-api.js";
const card = {
  padding: "1rem",
  background: "var(--bg-surface)",
  border: "1px solid var(--border)",
  borderRadius: "6px"
};
const field = { display: "block", width: "100%", boxSizing: "border-box", marginTop: "0.25rem" };
const muted = { color: "var(--text-muted)", fontSize: "0.85rem" };
const EMPTY_FORM = {
  enabled: false,
  applicationId: "",
  publicKeyHex: "",
  botToken: "",
  guildId: "",
  organizationId: "",
  adminChannelId: "",
  approvalWindowDays: "7"
};
function formFrom(view) {
  return {
    enabled: view.enabled,
    applicationId: view.applicationId ?? "",
    publicKeyHex: view.publicKeyHex ?? "",
    botToken: "",
    guildId: view.guildId ?? "",
    organizationId: view.organizationId ?? "",
    adminChannelId: view.adminChannelId ?? "",
    approvalWindowDays: String(view.approvalWindowDays)
  };
}
const orNull = (value) => value.trim() || null;
function DiscordBotPage() {
  const { user } = useAuth();
  const isAdmin = user?.role === "admin";
  const [view, setView] = useState(null);
  const [form, setForm] = useState(EMPTY_FORM);
  const [error, setError] = useState("");
  const [notice, setNotice] = useState("");
  const [busy, setBusy] = useState(false);
  const load = useCallback(async () => {
    try {
      const next = await discordBotApi.get();
      setView(next);
      setForm(formFrom(next));
      setError("");
    } catch (err) {
      setError(err.message);
    }
  }, []);
  useEffect(() => {
    if (isAdmin) void load();
  }, [isAdmin, load]);
  if (user && !isAdmin) return jsx(Navigate, { to: "/", replace: true });
  const save = async (event) => {
    event.preventDefault();
    setBusy(true);
    setError("");
    setNotice("");
    try {
      const token = form.botToken.trim();
      const next = await discordBotApi.update({
        enabled: form.enabled,
        applicationId: orNull(form.applicationId),
        publicKeyHex: orNull(form.publicKeyHex),
        ...token ? { botToken: token } : {},
        guildId: orNull(form.guildId),
        organizationId: orNull(form.organizationId),
        adminChannelId: orNull(form.adminChannelId),
        approvalWindowDays: Number(form.approvalWindowDays)
      });
      setView(next);
      setForm(formFrom(next));
      setNotice("保存しました。");
    } catch (err) {
      setError(err.message);
    } finally {
      setBusy(false);
    }
  };
  const registerCommands = async () => {
    setBusy(true);
    setError("");
    setNotice("");
    try {
      const result = await discordBotApi.registerCommands();
      setNotice(`スラッシュコマンドを登録しました: ${result.registered.map((name) => `/${name}`).join(", ") || "(なし)"}`);
    } catch (err) {
      setError(err.message);
    } finally {
      setBusy(false);
    }
  };
  const text = (key, label, placeholder = "", type = "text") => jsxs("label", { style: { display: "block", marginBottom: "0.5rem" }, children: [
    label,
    jsx(
      "input",
      {
        style: field,
        type,
        value: form[key],
        placeholder,
        disabled: busy,
        autoComplete: "off",
        onChange: (event) => setForm((prev) => ({ ...prev, [key]: event.target.value }))
      }
    )
  ] });
  const tokenHint = !view?.hasBotToken ? "未保存です。" : view.botTokenUnreadable ? "保存済みのトークンを読み出せません。入れ直してください。" : "保存済みです (表示しません)。変えるときだけ入力してください。";
  return jsxs("div", { style: { display: "grid", gap: "1rem" }, children: [
    jsx("h2", { children: "Discord Bot" }),
    jsxs("p", { style: muted, children: [
      "Discord のスラッシュコマンド ",
      jsx("code", { children: "/register" }),
      " (",
      jsx("code", { children: "/登録" }),
      ") で一回限りの登録リンクを本人だけに返す Bot です。 サーバーに参加して日が浅い人は、登録後に管理者の許可 (審査) が要ります。"
    ] }),
    view && jsxs("div", { style: card, children: [
      jsxs("p", { style: { margin: 0 }, children: [
        "状態: ",
        jsx("strong", { children: view.ready ? "動作可能" : "無効 (設定が揃っていないか、無効にしています)" })
      ] }),
      jsxs("p", { style: { ...muted, marginBottom: 0 }, children: [
        "Discord Developer Portal の ",
        jsx("strong", { children: "Interactions Endpoint URL" }),
        " には次を入れてください:",
        jsx("br", {}),
        jsx("code", { children: view.interactionsEndpointUrl })
      ] }),
      view.updatedAt && jsxs("p", { style: { ...muted, marginBottom: 0 }, children: [
        "最終更新: ",
        new Date(view.updatedAt).toLocaleString()
      ] })
    ] }),
    error && jsx("p", { role: "alert", style: { color: "var(--red, #f85149)" }, children: error }),
    notice && jsx("p", { role: "status", children: notice }),
    jsxs("form", { style: card, onSubmit: (event) => {
      void save(event);
    }, children: [
      jsxs("label", { style: { display: "block", marginBottom: "0.75rem" }, children: [
        jsx(
          "input",
          {
            type: "checkbox",
            checked: form.enabled,
            disabled: busy,
            onChange: (event) => setForm((prev) => ({ ...prev, enabled: event.target.checked }))
          }
        ),
        " 有効にする"
      ] }),
      text("applicationId", "Application ID", "123456789012345678"),
      text("publicKeyHex", "Public Key (64 桁の hex)"),
      jsxs("label", { style: { display: "block", marginBottom: "0.5rem" }, children: [
        "Bot トークン",
        jsx(
          "input",
          {
            style: field,
            type: "password",
            value: form.botToken,
            disabled: busy,
            autoComplete: "new-password",
            onChange: (event) => setForm((prev) => ({ ...prev, botToken: event.target.value }))
          }
        ),
        jsx("span", { style: muted, children: tokenHint })
      ] }),
      text("guildId", "サーバー (guild) ID"),
      text("organizationId", "登録した人を入れる Cernere の組織 ID (UUID)"),
      text("adminChannelId", "管理者だけが見えるチャンネル ID (空なら通知しない)"),
      text("approvalWindowDays", "サーバー参加から何日未満の人に管理者の許可を求めるか (0 で求めない)", "7", "number"),
      jsx("button", { type: "submit", disabled: busy, children: "保存" })
    ] }),
    jsxs("div", { style: card, children: [
      jsx("p", { style: { marginTop: 0 }, children: "保存済みの Application ID・Bot トークン・サーバー ID で、サーバーにスラッシュコマンドを登録します (何度押しても同じ内容で上書きします)。" }),
      jsx("button", { type: "button", disabled: busy, onClick: () => {
        void registerCommands();
      }, children: "スラッシュコマンドを登録" })
    ] })
  ] });
}
export {
  DiscordBotPage
};

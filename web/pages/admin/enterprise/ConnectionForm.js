import { jsx, jsxs } from "/vendor/jsx.js";
import { useState } from "/vendor/react.js";
import { Link } from "/vendor/router.js";
function ConnectionForm({ connection, configuration, busy, save }) {
  const [draft, setDraft] = useState(() => {
    if (connection) {
      const { revision: _revision, ...settings } = connection;
      return settings;
    }
    return {
      projectKey: "",
      organizationId: "",
      oidcClientId: "",
      teamDomain: "",
      audience: "",
      requireMfa: true,
      maxAuthenticationAge: 3600,
      maxSessionSeconds: 3600,
      isActive: false
    };
  });
  const field = (key, value) => setDraft((old) => ({ ...old, [key]: value }));
  const callback = draft.teamDomain ? `https://${draft.teamDomain}/cdn-cgi/access/callback` : "";
  const eligibleClients = configuration.clients.filter((client) => client.redirectUris.length === 1 && client.redirectUris[0] === callback);
  return jsx("form", { onSubmit: (event) => {
    event.preventDefault();
    void save("save_connection", {
      projectKey: draft.projectKey,
      organizationId: draft.organizationId,
      oidcClientId: draft.oidcClientId,
      teamDomain: draft.teamDomain,
      audience: draft.audience,
      requireMfa: draft.requireMfa,
      maxAuthenticationAge: draft.maxAuthenticationAge,
      maxSessionSeconds: draft.maxSessionSeconds,
      isActive: draft.isActive,
      expectedRevision: connection?.revision ?? null
    });
  }, children: jsxs("fieldset", { disabled: busy, style: { display: "grid", gap: "0.8rem", border: "1px solid var(--border)", padding: "1rem" }, children: [
    jsx("legend", { children: connection ? "接続・認証ポリシーの編集" : "企業接続の登録" }),
    jsxs("label", { children: [
      "プロジェクト ",
      jsxs("select", { required: true, disabled: !!connection, value: draft.projectKey, onChange: (e) => field("projectKey", e.target.value), children: [
        jsx("option", { value: "", children: "選択してください" }),
        configuration.projects.filter((project) => project.key === connection?.projectKey || !configuration.connections.some((c) => c.projectKey === project.key)).map((project) => jsxs("option", { value: project.key, children: [
          project.name,
          " (",
          project.key,
          ")",
          !project.isActive && "・無効"
        ] }, project.key))
      ] })
    ] }),
    jsxs("label", { children: [
      "組織 ",
      jsxs("select", { required: true, value: draft.organizationId, onChange: (e) => field("organizationId", e.target.value), children: [
        jsx("option", { value: "", children: "選択してください" }),
        configuration.organizations.map((org) => jsx("option", { value: org.id, children: org.name }, org.id))
      ] })
    ] }),
    jsxs("label", { children: [
      "Cloudflare Team domain ",
      jsx(
        "input",
        {
          required: true,
          placeholder: "example.cloudflareaccess.com",
          value: draft.teamDomain,
          onChange: (e) => setDraft((old) => ({ ...old, teamDomain: e.target.value.trim().toLowerCase(), oidcClientId: "" }))
        }
      )
    ] }),
    jsxs("label", { children: [
      "Application AUD ",
      jsx(
        "input",
        {
          required: true,
          pattern: "[a-f0-9]{64}",
          maxLength: 64,
          value: draft.audience,
          onChange: (e) => field("audience", e.target.value.trim().toLowerCase())
        }
      )
    ] }),
    callback && jsxs("p", { style: { overflowWrap: "anywhere" }, children: [
      "OIDC の Redirect URI: ",
      jsx("code", { children: callback })
    ] }),
    jsxs("label", { children: [
      "専用 OIDC クライアント ",
      jsxs("select", { required: true, value: draft.oidcClientId, onChange: (e) => field("oidcClientId", e.target.value), children: [
        jsx("option", { value: "", children: "選択してください" }),
        eligibleClients.map((client) => jsxs("option", { value: client.clientId, children: [
          client.name,
          !client.isActive && "・無効"
        ] }, client.clientId))
      ] })
    ] }),
    jsxs("p", { children: [
      jsx(Link, { to: "/oidc-clients", target: "_blank", rel: "noreferrer", children: "OIDC クライアントを登録" }),
      "し、上記 Redirect URI のみを設定してください。登録後は一覧を再読み込みします。"
    ] }),
    jsxs("label", { children: [
      jsx("input", { type: "checkbox", checked: draft.requireMfa, onChange: (e) => field("requireMfa", e.target.checked) }),
      " MFA を必須にする"
    ] }),
    jsxs("label", { children: [
      "再認証までの上限（秒） ",
      jsx(
        "input",
        {
          type: "number",
          required: true,
          min: 60,
          max: 86400,
          step: 1,
          value: draft.maxAuthenticationAge,
          onChange: (e) => field("maxAuthenticationAge", Number(e.target.value))
        }
      )
    ] }),
    jsxs("label", { children: [
      "企業セッションの上限（秒） ",
      jsx(
        "input",
        {
          type: "number",
          required: true,
          min: 60,
          max: 86400,
          step: 1,
          value: draft.maxSessionSeconds,
          onChange: (e) => field("maxSessionSeconds", Number(e.target.value))
        }
      )
    ] }),
    jsxs("label", { children: [
      jsx("input", { type: "checkbox", checked: draft.isActive, onChange: (e) => field("isActive", e.target.checked) }),
      " 接続を有効にする"
    ] }),
    jsx("p", { children: "保存すると、この接続の既存セッションは失効し、Cloudflare での再ログインが必要です。組織または Team domain を変更するとユーザー対応も解除されます。" }),
    jsx("button", { className: "primary", type: "submit", children: "接続設定を保存" })
  ] }) });
}
export {
  ConnectionForm
};

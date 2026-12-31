import { getAccessToken } from "./browser-token-store.js";
import { refreshBrowserAccessToken } from "./browser-refresh.js";
import { startAuthentication } from "./webauthn.js";
const API_BASE = "";
async function authorizeAction(action, resource, sessionId) {
  const begin = await actionRequest("begin", {
    action,
    resource,
    ...sessionId ? { sessionId } : {}
  });
  const response = await startAuthentication({
    optionsJSON: begin.options
  });
  const finish = await actionRequest("finish", {
    ceremonyId: begin.ceremonyId,
    response
  });
  return finish.proof;
}
function resolveBrowserActionTarget(module, action, payload, currentUserId) {
  const name = module === "login_alert" && (action === "start" || action === "remove") ? "login_alert.manage" : module === "enterprise" && action === "accept_suggestion" ? "enterprise.save_identity" : `${module}.${action}`;
  const p = asObject(payload);
  switch (name) {
    case "login_alert.manage":
      return { action: name, resource: requiredString(p, "channel") };
    case "user_access.decide":
      return { action: name, resource: requiredString(p, "userId") };
    case "device_session.revoke":
      return { action: name, resource: requiredString(p, "deviceId") };
    case "device_session.revoke_all":
      return { action: name, resource: requireCurrentUser(currentUserId) };
    case "account_recovery.issue":
      return { action: name, resource: requiredString(p, "userId") };
    case "account_recovery.revoke":
      return { action: name, resource: requiredString(p, "grantId") };
    case "enterprise.save_connection":
      return { action: name, resource: requiredString(p, "projectKey") };
    case "enterprise.save_identity":
    case "enterprise.revoke_user":
      return { action: name, resource: joinResource(p, "projectKey", "userId") };
    case "organization.delete":
      return { action: name, resource: requiredString(p, "organizationId") };
    case "member.remove":
    case "member.update_role":
      return { action: name, resource: joinResource(p, "organizationId", "userId") };
    case "project_definition.delete":
      return { action: name, resource: requiredString(p, "id") };
    case "org_project.disable":
      return { action: name, resource: joinResource(p, "organizationId", "projectDefinitionId") };
    case "user.delete_account":
      return { action: name, resource: optionalString(p, "userId") ?? requireCurrentUser(currentUserId) };
    case "managed_project.delete":
    case "managed_project.update_schema":
    case "managed_project.rotate_secret":
      return { action: name, resource: requiredString(p, "key") };
    case "oidc_client.rotate_secret":
    case "oidc_client.update_redirect_uris":
    case "oidc_client.disable":
    case "oidc_client.update_consent":
      return { action: name, resource: requiredString(p, "clientId") };
    case "mcp_connector.create":
      return { action: name, resource: requiredString(p, "project_key") };
    case "mcp_connector.update_permissions":
    case "mcp_connector.set_active":
      return { action: name, resource: requiredString(p, "connector_id") };
    case "mcp_grant.revoke":
      return { action: name, resource: requiredString(p, "grant_id") };
    case "mcp_device.register":
      return { action: name, resource: requiredString(p, "public_key") };
    case "mcp_device.revoke":
      return { action: name, resource: requiredString(p, "device_id") };
    // サービスの権限 (同意) の変更・取り消しはサービス単位で本人確認する。
    case "consent.decide":
    case "consent.revoke":
      return { action: name, resource: joinResource(p, "subjectKind", "subjectKey") };
    // Discord Bot の設定は 1 行だけ。server の DISCORD_BOT_SETTINGS_RESOURCE と揃える。
    case "discord_bot.update":
      return { action: name, resource: "settings" };
    default:
      return null;
  }
}
async function actionRequest(phase, body) {
  let token = getAccessToken();
  if (!token && await refreshBrowserAccessToken()) token = getAccessToken();
  if (!token) throw new Error("ログインセッションがありません。再度ログインしてください。");
  const makeRequest = (accessToken) => fetch(`${API_BASE}/api/auth/action/${phase}`, {
    method: "POST",
    headers: {
      "Authorization": `Bearer ${accessToken}`,
      "Content-Type": "application/json"
    },
    body: JSON.stringify(body)
  });
  let response = await makeRequest(token);
  if (response.status === 401) {
    token = await refreshBrowserAccessToken() ? getAccessToken() : null;
    if (token) response = await makeRequest(token);
  }
  const data = await response.json().catch(() => ({}));
  if (!response.ok) throw new Error(data.error ?? "Action authentication failed");
  return data;
}
function asObject(value) {
  return value && typeof value === "object" && !Array.isArray(value) ? value : {};
}
function requiredString(payload, key) {
  const value = payload[key];
  if (typeof value !== "string" || value.length === 0) throw new Error(`${key} is required`);
  return value;
}
function optionalString(payload, key) {
  const value = payload[key];
  return typeof value === "string" && value.length > 0 ? value : void 0;
}
function joinResource(payload, ...keys) {
  return keys.map((key) => requiredString(payload, key)).join(":");
}
function requireCurrentUser(userId) {
  if (!userId) throw new Error("Current user is unavailable");
  return userId;
}
export {
  authorizeAction,
  resolveBrowserActionTarget
};

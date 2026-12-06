import { getAccessToken } from "./browser-token-store";
import { refreshBrowserAccessToken } from "./browser-refresh";
import { startAuthentication } from "./webauthn";
import type {
  AuthenticationResponseJSON,
  PublicKeyCredentialRequestOptionsJSON,
} from "./webauthn";

const API_BASE = import.meta.env.VITE_API_BASE ?? "";

export type ProtectedAction =
  | "device_session.revoke"
  | "device_session.revoke_all"
  | "account_recovery.issue"
  | "account_recovery.revoke"
  | "enterprise.save_connection"
  | "enterprise.save_identity"
  | "enterprise.revoke_user"
  | "mfa.manage"
  | "passkey.register"
  | "passkey.delete"
  | "passkey.device_link"
  | "passkey.pairing_approve"
  | "recovery_code.issue"
  | "recovery_request.cancel"
  | "login_alert.manage"
  | "user_access.decide"
  | "oauth.link"
  | "oauth.unlink"
  | "organization.delete"
  | "member.remove"
  | "member.update_role"
  | "project_definition.delete"
  | "org_project.disable"
  | "user.delete_account"
  | "managed_project.delete"
  | "managed_project.update_schema"
  | "managed_project.rotate_secret"
  | "oidc_client.rotate_secret"
  | "oidc_client.update_redirect_uris"
  | "oidc_client.disable"
  | "oidc_client.update_consent"
  | "mcp_connector.create"
  | "mcp_connector.update_permissions"
  | "mcp_connector.set_active"
  | "mcp_grant.revoke"
  | "mcp_device.register"
  | "mcp_device.revoke"
  | "consent.decide"
  | "consent.revoke"
  | "federation.approve"
  | "federation.join"
  | "federation.set_primary"
  | "federation.remove"
  | "discord_bot.update";

interface ActionAuthBegin {
  ceremonyId: string;
  options: PublicKeyCredentialRequestOptionsJSON;
}

export async function authorizeAction(
  action: ProtectedAction,
  resource: string,
  sessionId?: string,
): Promise<string> {
  const begin = await actionRequest<ActionAuthBegin>("begin", {
    action,
    resource,
    ...(sessionId ? { sessionId } : {}),
  });
  const response: AuthenticationResponseJSON = await startAuthentication({
    optionsJSON: begin.options,
  });
  const finish = await actionRequest<{ proof: string }>("finish", {
    ceremonyId: begin.ceremonyId,
    response,
  });
  return finish.proof;
}

export function resolveBrowserActionTarget(
  module: string,
  action: string,
  payload: unknown,
  currentUserId: string | undefined,
): { action: ProtectedAction; resource: string } | null {
  // login_alert の start / remove は宛先の追加・削除で、サーバーは login_alert.manage を求める。
  // enterprise の accept_suggestion は対応付けの保存なので save_identity と同じ proof を取る。
  const name = (module === "login_alert" && (action === "start" || action === "remove")
    ? "login_alert.manage"
    : module === "enterprise" && action === "accept_suggestion"
      ? "enterprise.save_identity"
      : `${module}.${action}`) as ProtectedAction;
  const p = asObject(payload);
  switch (name) {
    case "login_alert.manage": return { action: name, resource: requiredString(p, "channel") };
    case "user_access.decide": return { action: name, resource: requiredString(p, "userId") };
    case "device_session.revoke": return { action: name, resource: requiredString(p, "deviceId") };
    case "device_session.revoke_all": return { action: name, resource: requireCurrentUser(currentUserId) };
    case "account_recovery.issue": return { action: name, resource: requiredString(p, "userId") };
    case "account_recovery.revoke": return { action: name, resource: requiredString(p, "grantId") };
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

async function actionRequest<T>(phase: "begin" | "finish", body: unknown): Promise<T> {
  let token = getAccessToken();
  if (!token && await refreshBrowserAccessToken()) token = getAccessToken();
  if (!token) throw new Error("ログインセッションがありません。再度ログインしてください。");
  const makeRequest = (accessToken: string) => fetch(`${API_BASE}/api/auth/action/${phase}`, {
    method: "POST",
    headers: {
      "Authorization": `Bearer ${accessToken}`,
      "Content-Type": "application/json",
    },
    body: JSON.stringify(body),
  });
  let response = await makeRequest(token);
  if (response.status === 401) {
    token = await refreshBrowserAccessToken() ? getAccessToken() : null;
    if (token) response = await makeRequest(token);
  }
  const data = await response.json().catch(() => ({})) as T & { error?: string };
  if (!response.ok) throw new Error(data.error ?? "Action authentication failed");
  return data;
}

function asObject(value: unknown): Record<string, unknown> {
  return value && typeof value === "object" && !Array.isArray(value)
    ? value as Record<string, unknown>
    : {};
}

function requiredString(payload: Record<string, unknown>, key: string): string {
  const value = payload[key];
  if (typeof value !== "string" || value.length === 0) throw new Error(`${key} is required`);
  return value;
}

function optionalString(payload: Record<string, unknown>, key: string): string | undefined {
  const value = payload[key];
  return typeof value === "string" && value.length > 0 ? value : undefined;
}

function joinResource(payload: Record<string, unknown>, ...keys: string[]): string {
  return keys.map((key) => requiredString(payload, key)).join(":");
}

function requireCurrentUser(userId: string | undefined): string {
  if (!userId) throw new Error("Current user is unavailable");
  return userId;
}

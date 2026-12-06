import { z } from "zod";

import { AppError } from "../error.js";

export const ACTION_AUTH_TTL_SECONDS = 5 * 60;

export const protectedActionSchema = z.enum([
  "service.operation",
  "enterprise.save_connection",
  "enterprise.save_identity",
  "enterprise.revoke_user",
  "mfa.manage",
  "device_session.revoke",
  "device_session.revoke_all",
  "account_recovery.issue",
  "account_recovery.revoke",
  "account_recovery.freeze",
  "passkey.register",
  "passkey.delete",
  "passkey.device_link",
  // パスキーのみ認証 (spec/plan/2026-10-14-passkey-only-authentication.md)
  "passkey.pairing_approve",
  "recovery_code.issue",
  "recovery_request.cancel",
  "login_alert.manage",
  "user_access.decide",
  "oauth.link",
  "oauth.unlink",
  "organization.delete",
  "member.remove",
  "member.update_role",
  "project_definition.delete",
  "org_project.disable",
  "user.delete_account",
  "managed_project.delete",
  "managed_project.update_schema",
  "managed_project.rotate_secret",
  "oidc_client.rotate_secret",
  "oidc_client.update_redirect_uris",
  "oidc_client.disable",
  "edge_idp.register",
  "edge_idp.update",
  "edge_idp.enable",
  "edge_idp.disable",
  "edge_idp.purge_user",
  // サービスの権限 (同意) の見直し。spec/plan/2026-10-15-service-consent-design.md §7.2
  "consent.decide",
  "consent.revoke",
  "oidc_client.update_consent",
  "mcp_connector.create",
  "mcp_connector.update_permissions",
  "mcp_connector.set_active",
  "mcp_grant.revoke",
  "mcp_device.register",
  "mcp_device.revoke",
  // アカウント連携 (spec/plan/2026-10-15-account-federation-design.md §4)。HTTP (/api/federation/*) だけで使う。
  "federation.approve",
  "federation.join",
  "federation.set_primary",
  "federation.remove",
  // Cernere の Discord Bot の設定 (spec/feature/vob-discord-registration.md §4)。1 行だけなので resource は固定。
  "discord_bot.update",
]);

/** discord_bot.update の resource。設定は 1 行だけなので固定文字列に束ねる。 */
export const DISCORD_BOT_SETTINGS_RESOURCE = "settings";

export type ProtectedAction = z.infer<typeof protectedActionSchema>;

export interface ActionTarget {
  action: ProtectedAction;
  resource: string;
}

export const actionTargetSchema = z.object({
  action: protectedActionSchema,
  resource: z.string().trim().min(1).max(512),
}).strict();

const protectedWsActions = new Set<ProtectedAction>([
  "login_alert.manage",
  "user_access.decide",
  "device_session.revoke",
  "device_session.revoke_all",
  "account_recovery.issue",
  "account_recovery.revoke",
  "account_recovery.freeze",
  "enterprise.save_connection",
  "enterprise.save_identity",
  "enterprise.revoke_user",
  "organization.delete",
  "member.remove",
  "member.update_role",
  "project_definition.delete",
  "org_project.disable",
  "user.delete_account",
  "managed_project.delete",
  "managed_project.update_schema",
  "managed_project.rotate_secret",
  "oidc_client.rotate_secret",
  "oidc_client.update_redirect_uris",
  "oidc_client.disable",
  "edge_idp.register",
  "edge_idp.update",
  "edge_idp.enable",
  "edge_idp.disable",
  "edge_idp.purge_user",
  "consent.decide",
  "consent.revoke",
  "oidc_client.update_consent",
  "mcp_connector.create",
  "mcp_connector.update_permissions",
  "mcp_connector.set_active",
  "mcp_grant.revoke",
  "mcp_device.register",
  "mcp_device.revoke",
  "discord_bot.update",
]);

export function resolveWsActionTarget(
  userId: string,
  module: string,
  actionName: string,
  payload: unknown,
): ActionTarget | null {
  // login_alert の start / remove は宛先の追加・削除なので同じ proof (login_alert.manage) を要求する。
  // enterprise の accept_suggestion は対応付けの保存なので save_identity と同じ proof を要求する。
  const action = module === "login_alert" && (actionName === "start" || actionName === "remove")
    ? "login_alert.manage"
    : module === "enterprise" && actionName === "accept_suggestion"
      ? "enterprise.save_identity"
      : `${module}.${actionName}`;
  const parsedAction = protectedActionSchema.safeParse(action);
  if (!parsedAction.success || !protectedWsActions.has(parsedAction.data)) return null;

  const p = asObject(payload);
  switch (parsedAction.data) {
    case "device_session.revoke": return target(parsedAction.data, requiredString(p, "deviceId"));
    case "login_alert.manage": return target(parsedAction.data, requiredString(p, "channel"));
    case "user_access.decide": return target(parsedAction.data, requiredString(p, "userId"));
    case "device_session.revoke_all": return target(parsedAction.data, userId);
    case "account_recovery.issue": return target(parsedAction.data, requiredString(p, "userId"));
    case "account_recovery.revoke": return target(parsedAction.data, requiredString(p, "grantId"));
    case "account_recovery.freeze": return target(parsedAction.data, requiredString(p, "userId"));
    case "enterprise.save_connection":
      return target(parsedAction.data, requiredString(p, "projectKey"));
    case "enterprise.save_identity":
    case "enterprise.revoke_user":
      return target(parsedAction.data, joinResource(p, "projectKey", "userId"));
    case "organization.delete":
      return target(parsedAction.data, requiredString(p, "organizationId"));
    case "member.remove":
    case "member.update_role":
      return target(parsedAction.data, joinResource(p, "organizationId", "userId"));
    case "project_definition.delete":
      return target(parsedAction.data, requiredString(p, "id"));
    case "org_project.disable":
      return target(parsedAction.data, joinResource(p, "organizationId", "projectDefinitionId"));
    case "user.delete_account":
      return target(parsedAction.data, optionalString(p, "userId") ?? userId);
    case "managed_project.delete":
    case "managed_project.update_schema":
    case "managed_project.rotate_secret":
      return target(parsedAction.data, requiredString(p, "key"));
    case "oidc_client.rotate_secret":
    case "oidc_client.update_redirect_uris":
    case "oidc_client.disable":
    case "oidc_client.update_consent":
      return target(parsedAction.data, requiredString(p, "clientId"));
    case "mcp_connector.create":
      return target(parsedAction.data, requiredString(p, "project_key"));
    case "mcp_connector.update_permissions":
    case "mcp_connector.set_active":
      return target(parsedAction.data, requiredString(p, "connector_id"));
    case "mcp_grant.revoke":
      return target(parsedAction.data, requiredString(p, "grant_id"));
    case "mcp_device.register":
      return target(parsedAction.data, requiredString(p, "public_key"));
    case "mcp_device.revoke":
      return target(parsedAction.data, requiredString(p, "device_id"));
    // 同意の変更・取り消しは対象サービス単位で束ねる (取り消しはそのサービスの利用停止)。
    case "consent.decide":
    case "consent.revoke":
      return target(parsedAction.data, joinResource(p, "subjectKind", "subjectKey"));
    // binding の変更は「どの CF Access アプリのアサーションを受理するか」を書き換える
    // = セッション発行の前提そのもの。 spec §11 に従い redirect URI 変更と同格に扱う。
    case "edge_idp.register":
    case "edge_idp.update":
    case "edge_idp.enable":
    case "edge_idp.disable":
      return target(parsedAction.data, requiredString(p, "projectKey"));
    case "edge_idp.purge_user":
      return target(parsedAction.data, requiredString(p, "userId"));
    case "discord_bot.update":
      return target(parsedAction.data, DISCORD_BOT_SETTINGS_RESOURCE);
    default:
      return null;
  }
}

function target(action: ProtectedAction, resource: string): ActionTarget {
  return actionTargetSchema.parse({ action, resource });
}

function asObject(value: unknown): Record<string, unknown> {
  if (!value || typeof value !== "object" || Array.isArray(value)) {
    throw AppError.badRequest("Action payload must be an object");
  }
  return value as Record<string, unknown>;
}

function requiredString(payload: Record<string, unknown>, key: string): string {
  const value = payload[key];
  if (typeof value !== "string" || value.length === 0) {
    throw AppError.badRequest(`${key} is required`);
  }
  return value;
}

function optionalString(payload: Record<string, unknown>, key: string): string | undefined {
  const value = payload[key];
  return typeof value === "string" && value.length > 0 ? value : undefined;
}

function joinResource(payload: Record<string, unknown>, ...keys: string[]): string {
  return keys.map((key) => requiredString(payload, key)).join(":");
}

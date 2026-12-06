import { verifyProjectSecret } from "../project/credentials.js";
import { OidcError } from "../oidc/error.js";
import { connectorPermissions } from "./connectors.js";
import { currentMcpGrant, findAccess, findRefresh, loadMcpCallingProject } from "./grant-state.js";
import { matchesMcpAudience } from "./policy.js";
import { readMcpAccess, removeMcpAccess, revokeMcpGrant, tokenHash } from "./token-store.js";

export interface McpIntrospectionRequest {
  token?: string;
  clientId?: string;
  clientSecret?: string;
  resource?: string;
}

export async function introspectMcpToken(input: McpIntrospectionRequest): Promise<Record<string, unknown>> {
  const caller = input.clientId && input.clientSecret ? await loadMcpCallingProject(input.clientId) : null;
  if (!caller || !input.clientSecret || !await verifyProjectSecret(input.clientSecret, caller.credentialHash)) {
    throw new OidcError("invalid_client", "Invalid project credentials", 401);
  }
  const hash = tokenHash(input.token, "access");
  if (!hash) return { active: false };
  const grant = await findAccess(hash);
  if (!grant || !matchesMcpAudience(grant, caller.key, input.resource)) return { active: false };
  const access = await readMcpAccess(hash);
  const current = access && await currentMcpGrant(grant);
  if (!access || !current) return { active: false };
  const permissions = connectorPermissions(grant.permissions, current.connector);
  if (!permissions.length || access.exp <= Math.floor(Date.now() / 1000)) return { active: false };
  // Recheck the authoritative generation after asynchronous Redis and identity reads.
  const latest = await findAccess(hash);
  if (!latest || latest.revokedAt) return { active: false };
  return {
    active: true, sub: current.identity.subject, cr_user_id: current.identity.subject,
    role: current.identity.role, display_name: current.identity.displayName, project_key: grant.projectKey,
    resource: grant.resource, client_id: grant.clientId, connector_id: grant.connectorId, device_id: grant.deviceId,
    scope: permissions.join(" "), permissions, exp: access.exp, iat: access.iat,
  };
}

export async function revokeMcpToken(clientId: string, token: string | undefined): Promise<void> {
  if (!token) throw new OidcError("invalid_request", "token is required");
  const access = tokenHash(token, "access");
  const refresh = tokenHash(token, "refresh");
  const grant = access ? await findAccess(access) : refresh ? (await findRefresh(refresh, clientId))?.grant : null;
  if (grant?.clientId !== clientId) return;
  const hash = await revokeMcpGrant(grant);
  if (hash) await removeMcpAccess(hash);
}

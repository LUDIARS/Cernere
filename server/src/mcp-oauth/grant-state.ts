import { and, eq } from "drizzle-orm";
import { db } from "../db/connection.js";
import { managedProjects, mcpGrants, mcpRefreshTokens, oidcClients } from "../db/schema.js";
import { currentUserSessionState } from "../auth/user-session-state.js";
import { requireServiceAccess, loadServiceIdentity, type ServiceIdentity } from "../federation/subject.js";
import { AppError } from "../error.js";
import { OidcError } from "../oidc/error.js";
import { currentMcpConnector, type McpConnector, type McpReader } from "./connectors.js";
import { readMcpDevice } from "./devices.js";
import type { McpGrant } from "./token-store.js";

export const invalidGrant = () => new OidcError("invalid_grant", "MCP grant is invalid, expired, or revoked");

export interface CurrentMcpGrant {
  connector: McpConnector;
  identity: ServiceIdentity;
}

export async function currentMcpGrant(grant: McpGrant, reader: McpReader = db): Promise<CurrentMcpGrant | null> {
  if (grant.revokedAt || grant.expiresAt.getTime() <= Date.now()) return null;
  const connector = await currentMcpConnector(grant, grant.clientId, reader);
  if (!connector) return null;
  const [client] = await reader.select({ active: oidcClients.isActive }).from(oidcClients)
    .where(eq(oidcClients.clientId, grant.clientId)).limit(1);
  if (!client?.active) return null;
  try {
    const state = await currentUserSessionState(grant.userId, reader);
    if (state.authEpoch !== grant.authEpoch) return null;
    if ((await requireServiceAccess(grant.userId, reader)).subject !== grant.subject) return null;
    const identity = await loadServiceIdentity(grant.userId, reader);
    if (!identity || identity.subject !== grant.subject) return null;
    if (grant.deviceId && !await readMcpDevice(grant.deviceId, grant.userId, grant.projectKey, grant.authEpoch, reader)) return null;
    return { connector, identity };
  } catch (err) {
    if (err instanceof AppError) return null;
    throw err;
  }
}

export async function findRefresh(hash: string, clientId: string, reader: McpReader = db) {
  const [row] = await reader.select({ token: mcpRefreshTokens, grant: mcpGrants }).from(mcpRefreshTokens)
    .innerJoin(mcpGrants, eq(mcpGrants.grantId, mcpRefreshTokens.grantId))
    .where(and(eq(mcpRefreshTokens.tokenHash, hash), eq(mcpGrants.clientId, clientId))).limit(1);
  return row ?? null;
}

export async function findAccess(hash: string): Promise<McpGrant | null> {
  const [grant] = await db.select().from(mcpGrants).where(eq(mcpGrants.accessTokenHash, hash)).limit(1);
  return grant ?? null;
}

export async function loadMcpCallingProject(clientId: string) {
  const [project] = await db.select({ key: managedProjects.key, credentialHash: managedProjects.clientSecretHash })
    .from(managedProjects).where(and(eq(managedProjects.clientId, clientId), eq(managedProjects.isActive, true))).limit(1);
  return project ?? null;
}

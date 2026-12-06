import { eq } from "drizzle-orm";
import { db } from "../db/connection.js";
import { mcpConnectors, mcpGrants, mcpRefreshTokens } from "../db/schema.js";
import { currentUserSessionState } from "../auth/user-session-state.js";
import { requireServiceAccess } from "../federation/subject.js";
import { OidcError } from "../oidc/error.js";
import type { AuthCodeRecord } from "../oidc/store.js";
import { connectorPermissions, currentMcpConnector } from "./connectors.js";
import { readMcpDevice } from "./devices.js";
import { currentMcpGrant, findRefresh, invalidGrant } from "./grant-state.js";
import { MCP_CHALLENGE_PATH } from "./policy.js";
import { consumeMcpRefreshChallenge, isMcpDeviceId } from "./refresh-challenge.js";
import {
  newTokenPair, persistTokenPair, removeMcpAccess, revokeMcpGrant, tokenHash, type McpTokenResponse,
} from "./token-store.js";

export interface McpTokenParams {
  refreshToken?: string;
  resource?: string;
  deviceId?: string;
  challengeId?: string;
  challengeResponse?: string;
}

export async function issueMcpTokens(code: AuthCodeRecord, params: McpTokenParams): Promise<McpTokenResponse> {
  const binding = code.mcp;
  if (!binding || (params.resource !== undefined && params.resource !== binding.resource)) {
    throw new OidcError("invalid_target", "resource does not match the authorization code");
  }
  return db.transaction(async (tx) => {
    // Serialize initial issuance with administrative connector deactivation.
    await tx.select({ id: mcpConnectors.connectorId }).from(mcpConnectors)
      .where(eq(mcpConnectors.connectorId, binding.connectorId)).for("share");
    const connector = await currentMcpConnector(binding, code.clientId, tx);
    if (!connector) throw invalidGrant();
    const state = await currentUserSessionState(code.userId, tx);
    if (state.authEpoch !== (code.authorization?.authEpoch ?? 0)) throw invalidGrant();
    const { subject } = await requireServiceAccess(code.userId, tx);
    if (subject !== binding.subject) throw invalidGrant();
    const authEpoch = state.authEpoch;
    const deviceId = params.deviceId ?? binding.deviceId;
    if (deviceId !== undefined && (!isMcpDeviceId(deviceId) || (binding.deviceId && binding.deviceId !== deviceId)
      || !await readMcpDevice(deviceId, code.userId, binding.projectKey, authEpoch, tx))) throw invalidGrant();
    const permissions = connectorPermissions(code.scope, connector);
    if (!permissions.length) throw new OidcError("invalid_scope", "No MCP permissions are currently authorized");

    const pair = newTokenPair();
    const now = Date.now();
    const expiry = new Date(now + connector.refreshTokenTtlSec * 1000);
    const [grant] = await tx.insert(mcpGrants).values({
      connectorId: binding.connectorId, projectKey: binding.projectKey, resource: binding.resource,
      clientId: code.clientId, userId: code.userId, subject, authEpoch, deviceId,
      permissions, requireDeviceChallenge: connector.requireDeviceChallenge,
      accessTokenHash: pair.accessHash, expiresAt: expiry,
    }).returning({ id: mcpGrants.grantId });
    return persistTokenPair(tx, pair, grant.id, now, accessLifetime(connector), expiry, permissions);
  });
}

type Rotation = { result: McpTokenResponse; cleanup: string } | { result: null; cleanup: string | null };

export async function rotateMcpTokens(clientId: string, params: McpTokenParams): Promise<McpTokenResponse> {
  const hash = tokenHash(params.refreshToken, "refresh");
  if (!hash) throw invalidGrant();
  const outcome = await db.transaction<Rotation>(async (tx) => {
    const refresh = await findRefresh(hash, clientId, tx);
    if (!refresh) throw invalidGrant();
    // Lock the family, then read the token again so a concurrent exchange cannot hide reuse.
    const [grant] = await tx.select().from(mcpGrants).where(eq(mcpGrants.grantId, refresh.grant.grantId)).for("update");
    const [token] = await tx.select().from(mcpRefreshTokens).where(eq(mcpRefreshTokens.tokenHash, hash)).limit(1);
    if (!grant || !token || grant.revokedAt) throw invalidGrant();
    if (token.usedAt) return { result: null, cleanup: await revokeMcpGrant(grant, tx) };
    if (token.expiresAt.getTime() <= Date.now()) throw invalidGrant();
    if (params.resource !== undefined && params.resource !== grant.resource) {
      throw new OidcError("invalid_target", "resource does not match the refresh token");
    }
    const current = await currentMcpGrant(grant, tx);
    if (!current) throw invalidGrant();
    const { connector } = current;
    let deviceId = grant.deviceId;
    if (deviceId || grant.requireDeviceChallenge || connector.requireDeviceChallenge) {
      if (!params.deviceId || !params.challengeId || !params.challengeResponse) {
        throw new OidcError("device_challenge_required", "Complete a device refresh challenge before exchanging this token");
      }
      if (!isMcpDeviceId(params.deviceId) || (deviceId && deviceId !== params.deviceId)) throw invalidGrant();
      const key = await readMcpDevice(params.deviceId, grant.userId, grant.projectKey, grant.authEpoch, tx);
      if (!key || !await consumeMcpRefreshChallenge(params.challengeId, params.challengeResponse, hash, params.deviceId, clientId, key)) {
        throw invalidGrant();
      }
      deviceId = params.deviceId;
    }
    const permissions = connectorPermissions(grant.permissions, connector);
    if (!permissions.length) throw new OidcError("invalid_scope", "No MCP permissions are currently authorized");

    const pair = newTokenPair();
    const now = Date.now();
    const expiry = new Date(now + connector.refreshTokenTtlSec * 1000);
    await tx.update(mcpRefreshTokens).set({ usedAt: new Date(now) }).where(eq(mcpRefreshTokens.tokenHash, hash));
    await tx.update(mcpGrants).set({
      permissions, deviceId, accessTokenHash: pair.accessHash, expiresAt: expiry,
      requireDeviceChallenge: grant.requireDeviceChallenge || connector.requireDeviceChallenge,
    }).where(eq(mcpGrants.grantId, grant.grantId));
    const result = await persistTokenPair(tx, pair, grant.grantId, now, accessLifetime(connector), expiry, permissions);
    return { result, cleanup: grant.accessTokenHash };
  });
  if (outcome.cleanup) await removeMcpAccess(outcome.cleanup);
  if (!outcome.result) throw invalidGrant();
  return outcome.result;
}

function accessLifetime(connector: { accessTokenTtlSec: number; refreshTokenTtlSec: number }): number {
  return Math.min(connector.accessTokenTtlSec, connector.refreshTokenTtlSec);
}

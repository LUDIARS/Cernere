import { createHmac, randomBytes } from "node:crypto";
import { and, eq, isNull } from "drizzle-orm";
import { config } from "../config.js";
import { db } from "../db/connection.js";
import { mcpGrants, mcpRefreshTokens } from "../db/schema.js";
import { devLog } from "../logging/dev-logger.js";
import { redis } from "../redis.js";

export type McpGrant = typeof mcpGrants.$inferSelect;
export type McpTransaction = Parameters<Parameters<typeof db.transaction>[0]>[0];
export type McpTokenKind = "access" | "refresh" | "challenge";

export function mcpHash(kind: McpTokenKind, value: string): string {
  // Separate the keyed digests from JWT signing and from each other.
  const key = createHmac("sha256", config.jwtSecret).update("cernere/mcp/oauth/v1/" + kind).digest();
  return createHmac("sha256", key).update(value).digest("hex");
}

export function tokenHash(token: string | undefined, kind: "access" | "refresh"): string | null {
  const prefix = kind === "access" ? "crma_" : "crmr_";
  if (!token?.startsWith(prefix) || !/^[A-Za-z0-9_-]{43}$/.test(token.slice(prefix.length))) return null;
  return mcpHash(kind, token);
}

const accessKey = (hash: string) => "mcp:oauth:access:" + hash;

export interface McpTokenResponse {
  access_token: string;
  refresh_token: string;
  token_type: "Bearer";
  expires_in: number;
  scope: string;
}

export function newTokenPair(): { accessToken: string; refreshToken: string; accessHash: string; refreshHash: string } {
  const accessToken = "crma_" + randomBytes(32).toString("base64url");
  const refreshToken = "crmr_" + randomBytes(32).toString("base64url");
  return { accessToken, refreshToken, accessHash: mcpHash("access", accessToken), refreshHash: mcpHash("refresh", refreshToken) };
}

export async function persistTokenPair(
  tx: McpTransaction, pair: ReturnType<typeof newTokenPair>, grantId: string, now: number, accessTtl: number,
  refreshExpiry: Date, permissions: string[],
): Promise<McpTokenResponse> {
  await tx.insert(mcpRefreshTokens).values({ grantId, tokenHash: pair.refreshHash, expiresAt: refreshExpiry });
  // A Redis record left by a failed commit cannot pass the DB's current access hash check.
  await redis.set(accessKey(pair.accessHash), JSON.stringify({
    iat: Math.floor(now / 1000), exp: Math.floor(now / 1000) + accessTtl,
  }), "EX", accessTtl);
  return {
    access_token: pair.accessToken, refresh_token: pair.refreshToken, token_type: "Bearer",
    expires_in: accessTtl, scope: permissions.join(" "),
  };
}

export async function readMcpAccess(hash: string): Promise<{ iat: number; exp: number } | null> {
  const raw = await redis.get(accessKey(hash));
  if (!raw) return null;
  const record = JSON.parse(raw) as { iat: number; exp: number } | null;
  return record && Number.isSafeInteger(record.iat) && Number.isSafeInteger(record.exp)
    && record.exp > Math.floor(Date.now() / 1000) ? record : null;
}

export async function removeMcpAccess(hash: string): Promise<void> {
  try { await redis.del(accessKey(hash)); }
  catch { devLog("mcp.oauth.access.cleanup_deferred"); }
  // The DB invalidates the access token even if Redis is down. Its key expires automatically.
}

export async function revokeMcpGrant(grant: McpGrant, tx: McpTransaction | typeof db = db): Promise<string | null> {
  const [row] = await tx.update(mcpGrants).set({ revokedAt: new Date() })
    .where(and(eq(mcpGrants.grantId, grant.grantId), isNull(mcpGrants.revokedAt)))
    .returning({ accessHash: mcpGrants.accessTokenHash });
  return row?.accessHash ?? null;
}

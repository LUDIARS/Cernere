import { randomBytes, timingSafeEqual } from "node:crypto";
import { z } from "zod";
import { redis } from "../redis.js";
import { OidcError } from "../oidc/error.js";
import { encryptMcpRefreshChallenge, type McpRefreshChallenge } from "./challenge-crypto.js";
import { readMcpDevice } from "./devices.js";
import { currentMcpGrant, findRefresh, invalidGrant } from "./grant-state.js";
import { MCP_CHALLENGE_TTL } from "./policy.js";
import { mcpHash, tokenHash } from "./token-store.js";

const deviceIdSchema = z.uuid();
const challengeIdPattern = /^[A-Za-z0-9_-]{43}$/;
const responsePattern = /^cernere-mcp-refresh:[A-Za-z0-9_-]{43}$/;
const challengeKey = (challengeId: string) => "mcp:oauth:challenge:" + challengeId;
const requestSchema = z.object({
  refresh_token: z.string().max(48),
  device_id: deviceIdSchema,
  client_id: z.string().min(1).max(128),
});

export function isMcpDeviceId(value: string | undefined): value is string {
  return deviceIdSchema.safeParse(value).success;
}

export async function createMcpRefreshChallenge(input: Record<string, unknown>): Promise<McpRefreshChallenge & { expires_in: number }> {
  const request = requestSchema.safeParse(input);
  if (!request.success) throw new OidcError("invalid_request", "refresh_token, device_id and client_id are required");
  const { refresh_token, device_id, client_id } = request.data;
  const hash = tokenHash(refresh_token, "refresh");
  const refresh = hash ? await findRefresh(hash, client_id) : null;
  if (!hash || !refresh || refresh.token.usedAt || refresh.token.expiresAt.getTime() <= Date.now()
    || (refresh.grant.deviceId && refresh.grant.deviceId !== device_id)
    || !await currentMcpGrant(refresh.grant)) throw invalidGrant();
  const publicKey = await readMcpDevice(device_id, refresh.grant.userId, refresh.grant.projectKey, refresh.grant.authEpoch);
  if (!publicKey) throw invalidGrant();

  const challengeId = randomBytes(32).toString("base64url");
  const plaintext = "cernere-mcp-refresh:" + randomBytes(32).toString("base64url");
  const envelope = encryptMcpRefreshChallenge(plaintext, challengeId, device_id, client_id, publicKey);
  const digest = challengeDigest(hash, device_id, client_id, publicKey, plaintext);
  await redis.set(challengeKey(challengeId), digest, "EX", MCP_CHALLENGE_TTL);
  return { ...envelope, expires_in: MCP_CHALLENGE_TTL };
}

function challengeDigest(refreshHash: string, deviceId: string, clientId: string, publicKey: string, response: string): string {
  return mcpHash("challenge", JSON.stringify([refreshHash, deviceId, clientId, publicKey, response]));
}

export async function consumeMcpRefreshChallenge(
  challengeId: string, response: string, refreshHash: string, deviceId: string, clientId: string, publicKey: string,
): Promise<boolean> {
  if (!challengeIdPattern.test(challengeId)) return false;
  const stored = await redis.getdel(challengeKey(challengeId));
  if (!stored || !/^[a-f0-9]{64}$/.test(stored) || !responsePattern.test(response)) return false;
  const proposed = challengeDigest(refreshHash, deviceId, clientId, publicKey, response);
  return timingSafeEqual(Buffer.from(stored, "hex"), Buffer.from(proposed, "hex"));
}

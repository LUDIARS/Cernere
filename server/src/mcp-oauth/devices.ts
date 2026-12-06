import { and, eq, isNull } from "drizzle-orm";
import { db } from "../db/connection.js";
import { deviceCredentials, mcpDeviceKeys } from "../db/schema.js";
import { assertUserSessionCurrent, currentUserSessionState } from "../auth/user-session-state.js";
import { readAuthenticationEvidence } from "../lib/authentication-evidence.js";
import { AppError } from "../error.js";
import type { McpReader } from "./connectors.js";

export async function readMcpDevice(
  deviceId: string, userId: string, projectKey: string, authEpoch: number, reader: McpReader = db,
): Promise<string | null> {
  const [mcp] = await reader.select({ key: mcpDeviceKeys.publicKey }).from(mcpDeviceKeys)
    .where(and(eq(mcpDeviceKeys.deviceId, deviceId), eq(mcpDeviceKeys.userId, userId),
      eq(mcpDeviceKeys.authEpoch, authEpoch), isNull(mcpDeviceKeys.revokedAt))).limit(1);
  if (mcp) return mcp.key;
  const [row] = await reader.select().from(deviceCredentials).where(and(eq(deviceCredentials.id, deviceId),
    eq(deviceCredentials.userId, userId), eq(deviceCredentials.proofProject, projectKey),
    isNull(deviceCredentials.revokedAt))).limit(1);
  if (!row?.proofPublicKey || row.authEpoch !== authEpoch) return null;
  const authentication = readAuthenticationEvidence(row.authentication);
  if (!authentication) return null;
  try {
    const state = await currentUserSessionState(userId, reader);
    await assertUserSessionCurrent({ ...state, authEpoch, deviceId, authentication }, reader);
  } catch (err) {
    if (err instanceof AppError) return null;
    throw err;
  }
  return row.proofPublicKey;
}

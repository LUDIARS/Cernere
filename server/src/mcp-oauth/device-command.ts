import { and, eq, isNull } from "drizzle-orm";
import { z } from "zod";
import { db } from "../db/connection.js";
import { mcpDeviceKeys, mcpGrants } from "../db/schema.js";
import { readDevicePublicKey } from "../auth/composite-device-proof.js";
import { currentUserSessionState } from "../auth/user-session-state.js";
import { AppError } from "../error.js";
import { removeMcpAccess } from "./token-store.js";

export async function mcpDeviceCommand(userId: string, action: string, input: unknown): Promise<unknown> {
  if (!userId) throw AppError.unauthorized("Authentication required");
  switch (action) {
    case "register": {
      const { public_key: key } = z.object({ public_key: z.string() }).parse(input);
      const publicKey = readDevicePublicKey(key);
      const { authEpoch } = await currentUserSessionState(userId);
      const [device] = await db.insert(mcpDeviceKeys).values({ userId, publicKey, authEpoch })
        .returning({ device_id: mcpDeviceKeys.deviceId });
      return device;
    }
    case "revoke": {
      const { device_id: deviceId } = z.object({ device_id: z.uuid() }).parse(input);
      const hashes = await db.transaction(async (tx) => {
        const [device] = await tx.update(mcpDeviceKeys).set({ revokedAt: new Date() })
          .where(and(eq(mcpDeviceKeys.deviceId, deviceId), eq(mcpDeviceKeys.userId, userId), isNull(mcpDeviceKeys.revokedAt)))
          .returning({ id: mcpDeviceKeys.deviceId });
        if (!device) return [];
        return tx.update(mcpGrants).set({ revokedAt: new Date() })
          .where(and(eq(mcpGrants.deviceId, deviceId), eq(mcpGrants.userId, userId), isNull(mcpGrants.revokedAt)))
          .returning({ hash: mcpGrants.accessTokenHash });
      });
      await Promise.all(hashes.map(({ hash }) => removeMcpAccess(hash)));
      return { revoked: true };
    }
    case "list":
      return db.select({ device_id: mcpDeviceKeys.deviceId, created_at: mcpDeviceKeys.createdAt, revoked_at: mcpDeviceKeys.revokedAt })
        .from(mcpDeviceKeys).where(eq(mcpDeviceKeys.userId, userId)).orderBy(mcpDeviceKeys.createdAt);
    default:
      throw AppError.badRequest("Unknown mcp_device action");
  }
}

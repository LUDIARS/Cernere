import { and, desc, eq } from "drizzle-orm";
import { z } from "zod";
import { db } from "../db/connection.js";
import { mcpGrants } from "../db/schema.js";
import { AppError } from "../error.js";
import { removeMcpAccess, revokeMcpGrant } from "./token-store.js";

export async function mcpGrantCommand(
  actorId: string, action: string, input: Record<string, unknown> = {}, requireAdmin: (userId: string) => Promise<void>,
): Promise<unknown> {
  if (!actorId) throw AppError.unauthorized("Authentication required");
  const { user_id: userId = actorId } = z.object({ user_id: z.uuid().optional() }).parse(input);
  if (userId !== actorId) await requireAdmin(actorId);
  switch (action) {
    case "list":
      return db.select({
        grantId: mcpGrants.grantId, projectKey: mcpGrants.projectKey, resource: mcpGrants.resource,
        connectorId: mcpGrants.connectorId, clientId: mcpGrants.clientId, deviceId: mcpGrants.deviceId,
        permissions: mcpGrants.permissions, createdAt: mcpGrants.createdAt, expiresAt: mcpGrants.expiresAt,
        revokedAt: mcpGrants.revokedAt,
      }).from(mcpGrants).where(eq(mcpGrants.userId, userId)).orderBy(desc(mcpGrants.createdAt));
    case "revoke": {
      const { grant_id: grantId } = z.object({ grant_id: z.uuid() }).parse(input);
      const [grant] = await db.select().from(mcpGrants)
        .where(and(eq(mcpGrants.grantId, grantId), eq(mcpGrants.userId, userId))).limit(1);
      if (!grant) throw AppError.notFound("MCP grant not found");
      const hash = await revokeMcpGrant(grant);
      if (hash) await removeMcpAccess(hash);
      return { revoked: true };
    }
    default:
      throw AppError.badRequest("Unknown mcp_grant action");
  }
}

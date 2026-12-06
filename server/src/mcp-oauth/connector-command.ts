import { and, eq, isNull } from "drizzle-orm";
import { z } from "zod";
import { db } from "../db/connection.js";
import { managedProjects, mcpConnectors, mcpGrants } from "../db/schema.js";
import { AppError } from "../error.js";
import { getClientByClientId } from "../oidc/clients.js";
import { MCP_ACCESS_TTL, MCP_PERMISSION, MCP_REFRESH_TTL, isMcpResource } from "./policy.js";
import { removeMcpAccess } from "./token-store.js";

const permissions = z.array(z.string().max(128).regex(MCP_PERMISSION)).max(100).transform((keys) => [...new Set(keys)]);
const id = z.uuid();
const create = z.object({
  project_key: z.string().min(1).max(128),
  resource: z.string().refine(isMcpResource),
  client_id: z.string().min(1).max(128).nullish(),
  allowed_permissions: permissions,
  require_device_challenge: z.boolean().default(true),
  access_token_ttl_sec: z.number().int().min(1).max(MCP_ACCESS_TTL).default(MCP_ACCESS_TTL),
  refresh_token_ttl_sec: z.number().int().min(1).max(MCP_REFRESH_TTL).default(MCP_REFRESH_TTL),
  is_active: z.boolean().default(true),
});

export async function mcpConnectorCommand(action: string, input: unknown): Promise<unknown> {
  switch (action) {
    case "create": {
      const p = create.parse(input);
      const [project] = await db.select({ active: managedProjects.isActive }).from(managedProjects)
        .where(eq(managedProjects.key, p.project_key)).limit(1);
      if (!project?.active) throw AppError.notFound("Active project not found");
      if (p.client_id && !(await getClientByClientId(p.client_id))?.isActive) throw AppError.notFound("Active OIDC client not found");
      const [connector] = await db.insert(mcpConnectors).values({
        projectKey: p.project_key, resource: p.resource, clientId: p.client_id,
        allowedPermissions: p.allowed_permissions, requireDeviceChallenge: p.require_device_challenge,
        accessTokenTtlSec: p.access_token_ttl_sec, refreshTokenTtlSec: p.refresh_token_ttl_sec, isActive: p.is_active,
      }).onConflictDoNothing().returning();
      if (!connector) throw AppError.withCode(409, "mcp_connector_exists", "An MCP connector already owns this resource and client");
      return connector;
    }
    case "list":
      return db.select().from(mcpConnectors).orderBy(mcpConnectors.projectKey, mcpConnectors.resource);
    case "update_permissions": {
      const p = z.object({ connector_id: id, allowed_permissions: permissions }).parse(input);
      const [connector] = await db.update(mcpConnectors).set({ allowedPermissions: p.allowed_permissions })
        .where(eq(mcpConnectors.connectorId, p.connector_id)).returning();
      if (!connector) throw AppError.notFound("MCP connector not found");
      return connector;
    }
    case "set_active": {
      const p = z.object({ connector_id: id, is_active: z.boolean() }).parse(input);
      const { connector, revoked } = await db.transaction(async (tx) => {
        const [connector] = await tx.update(mcpConnectors).set({ isActive: p.is_active })
          .where(eq(mcpConnectors.connectorId, p.connector_id)).returning();
        if (!connector) throw AppError.notFound("MCP connector not found");
        const revoked = p.is_active ? [] : await tx.update(mcpGrants).set({ revokedAt: new Date() })
          .where(and(eq(mcpGrants.connectorId, p.connector_id), isNull(mcpGrants.revokedAt)))
          .returning({ hash: mcpGrants.accessTokenHash });
        return { connector, revoked };
      });
      await Promise.all(revoked.map(({ hash }) => removeMcpAccess(hash)));
      return connector;
    }
    default:
      throw AppError.badRequest("Unknown mcp_connector action");
  }
}

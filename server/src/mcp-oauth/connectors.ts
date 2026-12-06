import { and, eq, isNull, or } from "drizzle-orm";
import { db, type Database } from "../db/connection.js";
import { managedProjects, mcpConnectors } from "../db/schema.js";
import type { OidcClientRecord } from "../oidc/clients.js";
import { MCP_PERMISSION, effectiveMcpPermissions, isMcpResource } from "./policy.js";

export type McpConnector = typeof mcpConnectors.$inferSelect;
export type McpReader = Pick<Database, "select">;

export interface McpAuthorization {
  connectorId: string;
  projectKey: string;
  resource: string;
}

export async function selectMcpConnector(client: OidcClientRecord, resource: string, projectKey?: string): Promise<McpConnector | null> {
  if (!isMcpResource(resource)) return null;
  const rows = await db.select({ connector: mcpConnectors, projectActive: managedProjects.isActive }).from(mcpConnectors)
    .innerJoin(managedProjects, eq(managedProjects.key, mcpConnectors.projectKey))
    .where(and(eq(mcpConnectors.resource, resource),
      or(eq(mcpConnectors.clientId, client.clientId), isNull(mcpConnectors.clientId))));
  const row = rows.find(({ connector }) => connector.clientId === client.clientId) ?? rows[0];
  if (!row?.projectActive || !row.connector.isActive) return null;
  return projectKey === undefined || projectKey === row.connector.projectKey ? row.connector : null;
}

export async function currentMcpConnector(binding: McpAuthorization, clientId: string, reader: McpReader = db): Promise<McpConnector | null> {
  const [row] = await reader.select({ connector: mcpConnectors }).from(mcpConnectors)
    .innerJoin(managedProjects, eq(managedProjects.key, mcpConnectors.projectKey))
    .where(and(eq(mcpConnectors.connectorId, binding.connectorId), eq(mcpConnectors.projectKey, binding.projectKey),
      eq(mcpConnectors.resource, binding.resource), eq(mcpConnectors.isActive, true), eq(managedProjects.isActive, true),
      or(eq(mcpConnectors.clientId, clientId), isNull(mcpConnectors.clientId)))).limit(1);
  return row?.connector ?? null;
}

export function parseMcpPermissions(scope: string): string[] {
  return scope.split(/\s+/u).filter((key) => MCP_PERMISSION.test(key));
}

export function connectorPermissions(requested: readonly string[], connector: McpConnector, consented = requested): string[] {
  return effectiveMcpPermissions(requested, connector.allowedPermissions, consented);
}

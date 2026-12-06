import { bigint, boolean, integer, pgTable, text, timestamp, uuid } from "drizzle-orm/pg-core";

export const mcpConnectors = pgTable("mcp_connectors", {
  connectorId: uuid("connector_id").primaryKey().defaultRandom(),
  projectKey: text("project_key").notNull(),
  resource: text("resource").notNull(),
  clientId: text("client_id"),
  allowedPermissions: text("allowed_permissions").array().notNull(),
  requireDeviceChallenge: boolean("require_device_challenge").notNull().default(true),
  accessTokenTtlSec: integer("access_token_ttl_sec").notNull().default(1800),
  refreshTokenTtlSec: integer("refresh_token_ttl_sec").notNull().default(2592000),
  isActive: boolean("is_active").notNull().default(true),
});

export const mcpDeviceKeys = pgTable("mcp_device_keys", {
  deviceId: uuid("device_id").primaryKey().defaultRandom(),
  userId: uuid("user_id").notNull(),
  publicKey: text("public_key").notNull(),
  authEpoch: bigint("auth_epoch", { mode: "number" }).notNull(),
  revokedAt: timestamp("revoked_at", { withTimezone: true }),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
});

export const mcpGrants = pgTable("mcp_grants", {
  grantId: uuid("grant_id").primaryKey().defaultRandom(),
  connectorId: uuid("connector_id").notNull(),
  clientId: text("client_id").notNull(),
  userId: uuid("user_id").notNull(),
  subject: uuid("subject").notNull(),
  projectKey: text("project_key").notNull(),
  resource: text("resource").notNull(),
  permissions: text("permissions").array().notNull(),
  authEpoch: bigint("auth_epoch", { mode: "number" }).notNull(),
  deviceId: uuid("device_id"),
  requireDeviceChallenge: boolean("require_device_challenge").notNull(),
  accessTokenHash: text("access_token_hash").notNull().unique(),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  expiresAt: timestamp("expires_at", { withTimezone: true }).notNull(),
  revokedAt: timestamp("revoked_at", { withTimezone: true }),
});

export const mcpRefreshTokens = pgTable("mcp_refresh_tokens", {
  tokenHash: text("token_hash").primaryKey(),
  grantId: uuid("grant_id").notNull(),
  expiresAt: timestamp("expires_at", { withTimezone: true }).notNull(),
  usedAt: timestamp("used_at", { withTimezone: true }),
});

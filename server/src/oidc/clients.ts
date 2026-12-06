/**
 * OIDC クライアント (RP) ストア
 *
 * Cernere を IdP とする OpenID Connect Relying Party (Cloudflare Access 等) の
 * 登録・参照・失効を扱う。 client_secret は bcrypt ハッシュで保存し、 平文は
 * 登録/ローテーション時の戻り値で 1 度だけ返す (= 再取得不可)。
 *
 * redirect_uri は完全一致リストでのみ許可する。 部分一致やワイルドカードは
 * open redirect / token 横取りの温床になるため採用しない。
 */

import bcrypt from "bcryptjs";
import { randomBytes } from "node:crypto";
import { eq } from "drizzle-orm";
import { db } from "../db/connection.js";
import * as schema from "../db/schema.js";
import { AppError } from "../error.js";
import { SUPPORTED_SCOPES } from "./scopes.js";
import { consentModeSchema, readConsentDeclaration, readConsentMode, type ConsentMode } from "../consent/declaration-schema.js";
import { validateConsentDeclaration } from "../consent/declaration.js";
import { capsFromOidcScopes } from "../consent/permission-keys.js";

export interface OidcClientPublic {
  id: string;
  clientId: string;
  name: string;
  redirectUris: string[];
  scopes: string[];
  isActive: boolean;
  tokenEndpointAuthMethod: string;
  mcpOnly: boolean;
  /** 同意の移行モード (管理者所有、既定 off) */
  consentMode: ConsentMode;
  /** 同意の宣言 (管理者所有)。未宣言は null */
  consent: unknown;
  lastUsedAt: string | null;
  createdAt: string;
}

export interface OidcClientRecord extends OidcClientPublic {
  clientSecretHash: string;
}

function toPublic(row: typeof schema.oidcClients.$inferSelect): OidcClientPublic {
  return {
    id: row.id,
    clientId: row.clientId,
    name: row.name,
    redirectUris: (row.redirectUris as string[]) ?? [],
    scopes: (row.scopes as string[]) ?? [],
    isActive: row.isActive,
    tokenEndpointAuthMethod: row.tokenEndpointAuthMethod,
    mcpOnly: row.mcpOnly,
    consentMode: readConsentMode(row.consentMode),
    consent: row.consent ?? null,
    lastUsedAt: row.lastUsedAt ? row.lastUsedAt.toISOString() : null,
    createdAt: row.createdAt.toISOString(),
  };
}

function normalizeRedirectUris(input: unknown): string[] {
  if (!Array.isArray(input)) throw AppError.badRequest("redirect_uris must be an array");
  const uris = input.map((u) => String(u).trim()).filter(Boolean);
  if (uris.length === 0) throw AppError.badRequest("at least one redirect_uri is required");
  for (const uri of uris) {
    let parsed: URL;
    try {
      parsed = new URL(uri);
    } catch {
      throw AppError.badRequest(`invalid redirect_uri: ${uri}`);
    }
    // フラグメントは OIDC で redirect_uri に含めてはならない。
    if (parsed.hash) throw AppError.badRequest(`redirect_uri must not contain a fragment: ${uri}`);
    // http は localhost 開発時のみ許容、 それ以外は https を要求。
    if (parsed.protocol !== "https:" && parsed.hostname !== "localhost" && parsed.hostname !== "127.0.0.1") {
      throw AppError.badRequest(`redirect_uri must use https (got ${uri})`);
    }
  }
  return uris;
}

function normalizeScopes(input: unknown): string[] {
  if (input === undefined || input === null) return [...SUPPORTED_SCOPES];
  if (!Array.isArray(input)) throw AppError.badRequest("scopes must be an array");
  const scopes = input.map((s) => String(s).trim()).filter(Boolean);
  if (!scopes.includes("openid")) scopes.unshift("openid");
  for (const s of scopes) {
    if (!(SUPPORTED_SCOPES as readonly string[]).includes(s)) throw AppError.badRequest(`unsupported scope: ${s}`);
  }
  return scopes;
}

function validateMcpRedirectUris(uris: readonly string[]): void {
  for (const uri of uris) {
    const url = new URL(uri);
    if (uri.includes("#") || url.username || url.password || (url.protocol !== "https:"
      && !(url.protocol === "http:" && ["localhost", "127.0.0.1"].includes(url.hostname)))) {
      throw AppError.badRequest("Invalid MCP redirect_uri");
    }
  }
}

export interface RegisterResult {
  client: OidcClientPublic;
  /** 平文 client_secret。 ここでしか取得できない。 */
  clientSecret: string | null;
}

/** 新規 RP を登録する。 戻り値の clientSecret は再取得不可。 */
export async function registerClient(
  p: Record<string, unknown> | undefined,
  createdBy: string | null,
  dcr?: { mcpOnly: true; tokenEndpointAuthMethod: "none" | "client_secret_basic" | "client_secret_post" },
): Promise<RegisterResult> {
  const name = typeof p?.name === "string" ? p.name.trim() : "";
  if (!name) throw AppError.badRequest("name is required");

  const redirectUris = normalizeRedirectUris(p?.redirectUris ?? p?.redirect_uris);
  const scopes = normalizeScopes(p?.scopes);
  const tokenEndpointAuthMethod = dcr?.tokenEndpointAuthMethod ?? p?.token_endpoint_auth_method ?? "client_secret_basic";
  if (tokenEndpointAuthMethod !== "none" && tokenEndpointAuthMethod !== "client_secret_basic"
    && tokenEndpointAuthMethod !== "client_secret_post") throw AppError.badRequest("Invalid token_endpoint_auth_method");
  const mcpOnly = !!dcr || p?.mcp_only === true || tokenEndpointAuthMethod === "none";
  if (mcpOnly) validateMcpRedirectUris(redirectUris);

  // client_id は推測困難な公開識別子。 client_secret は高エントロピー乱数。
  const clientId = `oidc_${randomBytes(12).toString("hex")}`;
  const clientSecret = tokenEndpointAuthMethod === "none" ? null : randomBytes(32).toString("base64url");
  const clientSecretHash = clientSecret ? await bcrypt.hash(clientSecret, 12) : "";

  const rows = await db.insert(schema.oidcClients).values({
    clientId,
    clientSecretHash,
    tokenEndpointAuthMethod,
    mcpOnly,
    name,
    redirectUris,
    scopes,
    createdBy: createdBy ?? undefined,
  }).returning();

  return { client: toPublic(rows[0]), clientSecret };
}

export async function listClients(): Promise<OidcClientPublic[]> {
  const rows = await db.select().from(schema.oidcClients);
  return rows.map(toPublic);
}

/** clientId から RP を取得する (内部用、 secret ハッシュ込み)。 */
export async function getClientByClientId(clientId: string): Promise<OidcClientRecord | null> {
  const rows = await db.select().from(schema.oidcClients)
    .where(eq(schema.oidcClients.clientId, clientId)).limit(1);
  if (rows.length === 0) return null;
  const row = rows[0];
  return { ...toPublic(row), clientSecretHash: row.clientSecretHash };
}

/** client_secret を検証する (bcrypt)。 */
export async function verifyClientSecret(record: OidcClientRecord, secret: string): Promise<boolean> {
  return bcrypt.compare(secret, record.clientSecretHash);
}

/** redirect_uri が登録済みリストに完全一致するか。 */
export function isRedirectUriAllowed(record: OidcClientRecord, redirectUri: string): boolean {
  return record.redirectUris.includes(redirectUri);
}

export async function rotateSecret(clientId: string): Promise<{ client: OidcClientPublic; clientSecret: string }> {
  const existing = await getClientByClientId(clientId);
  if (!existing) throw AppError.notFound("OIDC client not found");
  if (existing.tokenEndpointAuthMethod === "none") throw AppError.badRequest("Public clients have no secret");
  const clientSecret = randomBytes(32).toString("base64url");
  const clientSecretHash = await bcrypt.hash(clientSecret, 12);
  const rows = await db.update(schema.oidcClients)
    .set({ clientSecretHash, updatedAt: new Date() })
    .where(eq(schema.oidcClients.clientId, clientId)).returning();
  return { client: toPublic(rows[0]), clientSecret };
}

export async function updateRedirectUris(clientId: string, input: unknown): Promise<OidcClientPublic> {
  const redirectUris = normalizeRedirectUris(input);
  const client = await getClientByClientId(clientId);
  if (!client) throw AppError.notFound("OIDC client not found");
  if (client.mcpOnly) validateMcpRedirectUris(redirectUris);
  const rows = await db.update(schema.oidcClients)
    .set({ redirectUris, updatedAt: new Date() })
    .where(eq(schema.oidcClients.clientId, clientId)).returning();
  if (rows.length === 0) throw AppError.notFound("OIDC client not found");
  return toPublic(rows[0]);
}

export async function setActive(clientId: string, isActive: boolean): Promise<OidcClientPublic> {
  const rows = await db.update(schema.oidcClients)
    .set({ isActive, updatedAt: new Date() })
    .where(eq(schema.oidcClients.clientId, clientId)).returning();
  if (rows.length === 0) throw AppError.notFound("OIDC client not found");
  return toPublic(rows[0]);
}

export async function touchLastUsed(clientId: string): Promise<void> {
  await db.update(schema.oidcClients)
    .set({ lastUsedAt: new Date() })
    .where(eq(schema.oidcClients.clientId, clientId));
}

/**
 * 同意の移行モードと宣言を更新する (管理者のみ)。OIDC client には schema_definition が無いので列で持つ。
 * 宣言は client の scopes を上限として検証し、版を下げる更新は拒否する。undefined の項目は変えない。
 */
export async function updateConsent(clientId: string, modeInput: unknown, consentInput: unknown): Promise<OidcClientPublic> {
  const existing = await getClientByClientId(clientId);
  if (!existing) throw AppError.notFound("OIDC client not found");
  const patch: Partial<typeof schema.oidcClients.$inferInsert> = { updatedAt: new Date() };
  if (modeInput !== undefined) {
    const mode = consentModeSchema.safeParse(modeInput);
    if (!mode.success) throw AppError.badRequest("consentMode must be off, warn or enforce");
    patch.consentMode = mode.data;
  }
  if (consentInput !== undefined) {
    if (consentInput === null) {
      patch.consent = null;
    } else {
      const previous = readConsentDeclaration(existing.consent);
      const checked = validateConsentDeclaration(consentInput, capsFromOidcScopes(existing.scopes), previous?.version ?? null, previous);
      if (!checked.ok) throw AppError.badRequest(`Invalid consent declaration: ${checked.errors.join("; ")}`);
      patch.consent = checked.declaration;
    }
  }
  const rows = await db.update(schema.oidcClients).set(patch)
    .where(eq(schema.oidcClients.clientId, clientId)).returning();
  return toPublic(rows[0]);
}

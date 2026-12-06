/**
 * OIDC Provider コアロジック
 *
 * authorize → consent → code → token → userinfo の各ステップを束ねる。
 * HTTP 非依存 (http/oidc-handler.ts から呼ばれる純粋なサービス層)。
 *
 * フロー (認可コード + PKCE、 consent はフロント仲介):
 *   1. RP → GET /oidc/authorize         createAuthorization() で検証 → consent 画面へ
 *   2. フロント → POST /api/auth/oidc/approve  approve() が code 発行 → RP へ redirect
 *   3. RP → POST /oidc/token            exchangeToken() が id_token + access_token 発行
 *   4. RP → GET /oidc/userinfo          userinfo() が claims 返却
 */

import { eq } from "drizzle-orm";
import type { JwtClaims } from "../auth/jwt.js";
import { checkOidcAuthentication, enterpriseOidcClaims } from "../enterprise/oidc-policy.js";
import { db } from "../db/connection.js";
import * as schema from "../db/schema.js";
import { AppError } from "../error.js";
import { signIdToken } from "../auth/oidc-keys.js";
import { config } from "../config.js";
import { devLog } from "../logging/dev-logger.js";
import { assertUserSessionCurrent, currentUserSessionState, type UserSessionState } from "../auth/user-session-state.js";
import { requireServiceAccess, resolveServiceSubject, serviceSubjectId } from "../federation/subject.js";
import { readAuthenticationEvidence } from "../lib/authentication-evidence.js";
import { isPkceS256Challenge } from "../lib/crypto/pkce.js";
import { connectorPermissions, currentMcpConnector, parseMcpPermissions, selectMcpConnector, type McpAuthorization } from "../mcp-oauth/connectors.js";
import { readMcpDevice } from "../mcp-oauth/devices.js";
import { issueMcpTokens, rotateMcpTokens, type McpTokenParams } from "../mcp-oauth/exchange.js";
import { isMcpDeviceId } from "../mcp-oauth/refresh-challenge.js";
import type { McpTokenResponse } from "../mcp-oauth/token-store.js";
import { oidcConsentInfo, settleOidcConsent, withoutDeniedScopes, type OidcConsentInfo } from "../consent/oidc-consent.js";
import {
  getClientByClientId,
  isRedirectUriAllowed,
  touchLastUsed,
  verifyClientSecret,
  type OidcClientRecord,
} from "./clients.js";
import {
  ACCESS_TOKEN_TTL_SEC,
  ID_TOKEN_TTL_SEC,
  buildClaims,
  discoveryDocument,
  intersectScopes,
  parseScope,
  verifyPkceS256,
  type ClaimSourceUser,
} from "./scopes.js";
import {
  consumeAuthCode,
  consumeAuthRequest,
  getAccessToken,
  getAuthRequest,
  putAccessToken,
  putAuthCode,
  putAuthRequest,
} from "./store.js";

import { OidcError } from "./error.js";
export { OidcError } from "./error.js";

// ── 共通ヘルパー ────────────────────────────────────────────

function appendQuery(base: string, params: Record<string, string | undefined>): string {
  const url = new URL(base);
  for (const [k, v] of Object.entries(params)) {
    if (v !== undefined && v !== "") url.searchParams.set(k, v);
  }
  return url.toString();
}

/**
 * RP へ渡す利用者。sub は連携番号、claims (名前・メール等) は主のもの
 * (spec/plan/2026-10-15-account-federation-design.md §3)。
 */
async function loadClaimUser(userId: string): Promise<ClaimSourceUser | null> {
  const resolved = await resolveServiceSubject(userId);
  const rows = await db.select().from(schema.users)
    .where(eq(schema.users.id, resolved.primaryUserId)).limit(1);
  if (rows.length === 0) return null;
  const u = rows[0];
  return {
    id: resolved.subject,
    email: u.email,
    displayName: u.displayName,
    login: u.login,
    avatarUrl: u.avatarUrl,
    hasVerifiedIdentity: !!u.googleId || u.githubId != null,
  };
}

// ── authorize ───────────────────────────────────────────────

export type AuthorizeOutcome =
  | { kind: "consent"; requestId: string }
  | { kind: "redirect"; url: string };

/**
 * authorize リクエストを検証し、 consent 画面へ進めるか error redirect を返す。
 *
 * client_id / redirect_uri が不正なときは「安全に redirect できない」ため
 * AppError を throw する (呼び出し側はエラーページを表示)。 それ以降の検証
 * エラーは redirect_uri に error= を付けて返す (RFC 6749 §4.1.2.1)。
 */
export async function createAuthorization(q: URLSearchParams): Promise<AuthorizeOutcome> {
  const clientId = q.get("client_id") ?? "";
  const redirectUri = q.get("redirect_uri") ?? "";

  if (!clientId) throw AppError.badRequest("client_id is required");
  const client = await getClientByClientId(clientId);
  if (!client || !client.isActive) throw AppError.badRequest("Unknown or inactive client_id");

  if (!redirectUri) throw AppError.badRequest("redirect_uri is required");
  if (!isRedirectUriAllowed(client, redirectUri)) {
    throw AppError.badRequest("redirect_uri does not match any registered URI");
  }

  // ここから先のエラーは redirect_uri に返す。
  const state = q.get("state") ?? undefined;
  const responseType = q.get("response_type") ?? "";
  if (responseType !== "code") {
    return {
      kind: "redirect",
      url: appendQuery(redirectUri, {
        error: "unsupported_response_type",
        error_description: "only response_type=code is supported",
        state,
      }),
    };
  }

  const rawScope = q.get("scope") ?? "";
  const requested = parseScope(rawScope);
  const mcpPermissions = parseMcpPermissions(rawScope);
  const resource = q.get("resource") ?? undefined;
  const projectKey = q.get("target_project_key") ?? undefined;
  const deviceId = q.get("device_id") ?? undefined;
  const useMcp = client.mcpOnly || projectKey !== undefined || (resource !== undefined && !requested.includes("openid"));
  let mcp: (McpAuthorization & { deviceId?: string }) | undefined;
  let scope = intersectScopes(requested, client.scopes);
  if (useMcp) {
    const connector = resource && q.getAll("resource").length === 1
      ? await selectMcpConnector(client, resource, projectKey) : null;
    if (!connector) return { kind: "redirect", url: appendQuery(redirectUri, { error: "invalid_target", state }) };
    if (deviceId !== undefined && !isMcpDeviceId(deviceId)) {
      return { kind: "redirect", url: appendQuery(redirectUri, { error: "invalid_request", state }) };
    }
    scope = connectorPermissions(mcpPermissions, connector);
    if (!scope.length) return { kind: "redirect", url: appendQuery(redirectUri, { error: "invalid_scope", state }) };
    mcp = { connectorId: connector.connectorId, projectKey: connector.projectKey, resource: connector.resource, deviceId };
  } else if (!requested.includes("openid")) {
    return {
      kind: "redirect",
      url: appendQuery(redirectUri, {
        error: "invalid_scope",
        error_description: "the 'openid' scope is required",
        state,
      }),
    };
  }
  const codeChallenge = q.get("code_challenge") ?? undefined;
  const codeChallengeMethod = q.get("code_challenge_method") ?? undefined;
  if ((mcp || client.tokenEndpointAuthMethod === "none" || codeChallenge || codeChallengeMethod)
    && (codeChallengeMethod !== "S256" || !isPkceS256Challenge(codeChallenge))) {
    return {
      kind: "redirect",
      url: appendQuery(redirectUri, {
        error: "invalid_request",
        error_description: "only S256 code_challenge_method is supported",
        state,
      }),
    };
  }

  const prompts = (q.get("prompt") ?? "").split(" ").filter(Boolean);
  const maxAgeRaw = q.get("max_age");
  if (prompts.some((p) => !["none", "login", "consent", "select_account"].includes(p))
    || (prompts.includes("none") && prompts.length > 1)
    || (maxAgeRaw !== null && (!/^\d+$/.test(maxAgeRaw) || !Number.isSafeInteger(Number(maxAgeRaw))))) {
    return { kind: "redirect", url: appendQuery(redirectUri, { error: "invalid_request", state }) };
  }
  // No silent-consent store exists; prompt=none must never open interactive UI.
  if (prompts.includes("none")) return { kind: "redirect", url: appendQuery(redirectUri, { error: "interaction_required", state }) };
  const requestId = await putAuthRequest({
    createdAtMs: Date.now(),
    forceReauth: prompts.includes("login") || prompts.includes("select_account") || (maxAgeRaw !== null && Number(maxAgeRaw) === 0),
    maxAge: maxAgeRaw === null ? undefined : Number(maxAgeRaw),
    clientId,
    redirectUri,
    scope,
    state,
    nonce: q.get("nonce") ?? undefined,
    codeChallenge,
    codeChallengeMethod,
    mcp,
  });

  devLog("oidc.authorize.created", { clientId, requestId, scope });
  return { kind: "consent", requestId };
}

// ── consent ─────────────────────────────────────────────────

export interface ConsentInfo {
  clientName: string;
  scopes: string[];
  redirectUri: string;
  reauthenticationRequired: boolean;
  authenticationMessage?: string;
  /** サービスの権限確認 (必須/推奨・誰が読めるか)。consent_mode off の RP は null (従来の表示) */
  consent: OidcConsentInfo | null;
  mcp?: { projectKey: string; resource: string; permissions: string[] };
}

export async function getConsentInfo(requestId: string, claims?: JwtClaims): Promise<ConsentInfo | null> {
  const req = await getAuthRequest(requestId);
  if (!req) return null;
  const client = await getClientByClientId(req.clientId);
  if (!client?.isActive || !isRedirectUriAllowed(client, req.redirectUri)) return null;
  const connector = req.mcp && await currentMcpConnector(req.mcp, req.clientId);
  if (req.mcp && !connector) return null;
  let authenticationMessage: string | undefined;
  if (claims) {
    try { await checkOidcAuthentication(req.clientId, claims.sub, claims.authentication, req); }
    catch (error) {
      if (!(error instanceof AppError) || error.statusCode !== 401) throw error;
      authenticationMessage = error.message;
    }
  }
  return { clientName: client.name, scopes: req.scope, redirectUri: req.redirectUri,
    reauthenticationRequired: !claims || !!authenticationMessage, authenticationMessage,
    consent: connector ? null : await oidcConsentInfo(req.clientId, claims ? await serviceSubjectId(claims.sub) : null),
    mcp: connector ? { projectKey: connector.projectKey, resource: connector.resource,
      permissions: connectorPermissions(req.scope, connector) } : undefined };
}

/** 承認は main の provenance 検査 (authEpoch/デバイス失効) と、 企業接続ポリシーの両方を通す。
 *  source には検証済み JwtClaims をそのまま渡す (exp を見てログインセッション切れも弾く)。 */
export async function approveAuthorization(requestId: string, userId: string, authentication?: unknown,
  source?: UserSessionState & { exp?: number }, chosenRecommended?: readonly string[],
  chosenMcpPermissions?: readonly string[]): Promise<{ redirectTo: string }> {
  if (source?.exp !== undefined && source.exp * 1000 <= Date.now()) throw AppError.unauthorized("Login session expired");
  const authorization = source ?? { ...await currentUserSessionState(userId), authentication: readAuthenticationEvidence(authentication) };
  if (authorization.sub !== userId) throw AppError.unauthorized("OIDC session user mismatch");
  await assertUserSessionCurrent(authorization);
  // 外部の RP へ身元を渡すのは許可済みのユーザーだけ (許可制 案 A。連携していれば主の許可状態)。
  const { subject } = await requireServiceAccess(userId);
  const req = await getAuthRequest(requestId);
  if (!req) throw AppError.badRequest("Invalid or expired authorization request");
  const client = await getClientByClientId(req.clientId);
  if (!client?.isActive || !isRedirectUriAllowed(client, req.redirectUri)) throw AppError.forbidden("OIDC client changed");
  const facts = await checkOidcAuthentication(req.clientId, userId, authorization.authentication, req);
  // 同意 (consent_mode warn/enforce の RP): 判断を保存し、拒否した scope は code に載せない。
  // 同意記録は連携番号で持つ (どのアカウントで入っても同じ同意)。
  let scope: string[];
  if (req.mcp) {
    const connector = await currentMcpConnector(req.mcp, req.clientId);
    // Enterprise connections have their own session lifetime and claim contract.
    if (!connector || facts.enterprise) throw AppError.forbidden("MCP authorization is unavailable for this client");
    if (req.mcp.deviceId && !await readMcpDevice(req.mcp.deviceId, userId, req.mcp.projectKey, authorization.authEpoch ?? 0)) {
      throw AppError.forbidden("MCP device is not available for this user");
    }
    scope = connectorPermissions(req.scope, connector, chosenMcpPermissions ?? []);
    if (!scope.length) throw AppError.badRequest("Select at least one MCP permission");
  } else {
    scope = await settleOidcConsent(subject, req.clientId, req.scope, chosenRecommended);
  }
  if (!await consumeAuthRequest(requestId)) throw AppError.badRequest("Authorization request already used");

  const code = await putAuthCode({
    clientId: req.clientId,
    redirectUri: req.redirectUri,
    scope,
    nonce: req.nonce,
    codeChallenge: req.codeChallenge,
    userId,
    authorization,
    enterprise: facts.enterprise,
    mcp: req.mcp ? { ...req.mcp, subject } : undefined,
  });

  devLog("oidc.authorize.approved", { clientId: req.clientId, userId, requestId });
  return { redirectTo: appendQuery(req.redirectUri, { code, state: req.state }) };
}

export async function denyAuthorization(requestId: string): Promise<{ redirectTo: string }> {
  const req = await consumeAuthRequest(requestId);
  if (!req) throw AppError.badRequest("Invalid or expired authorization request");
  return {
    redirectTo: appendQuery(req.redirectUri, {
      error: "access_denied",
      error_description: "the user denied the authorization request",
      state: req.state,
    }),
  };
}

// ── token ───────────────────────────────────────────────────

export interface TokenRequestParams extends McpTokenParams {
  grantType?: string;
  code?: string;
  redirectUri?: string;
  clientId?: string;
  clientSecret?: string;
  clientAuthMethod?: "client_secret_basic" | "client_secret_post";
  codeVerifier?: string;
}

export interface TokenResponse {
  access_token: string;
  token_type: "Bearer";
  expires_in: number;
  id_token: string;
  scope: string;
}

/** client を認証する。 client_secret_basic / post の両方を受ける。 */
export async function authenticateClient(params: TokenRequestParams): Promise<OidcClientRecord> {
  const { clientId, clientSecret } = params;
  if (!clientId) throw new OidcError("invalid_client", "client_id is required", 401);
  const client = await getClientByClientId(clientId);
  if (!client || !client.isActive) {
    throw new OidcError("invalid_client", "unknown or inactive client", 401);
  }
  if (client.tokenEndpointAuthMethod === "none") {
    if (!params.clientAuthMethod && clientSecret === undefined) return client;
    throw new OidcError("invalid_client", "Public clients must omit client credentials", 401);
  }
  if (!clientSecret || (client.mcpOnly && client.tokenEndpointAuthMethod !== params.clientAuthMethod)) {
    throw new OidcError("invalid_client", "Client authentication failed", 401);
  }
  const ok = await verifyClientSecret(client, clientSecret);
  if (!ok) throw new OidcError("invalid_client", "invalid client credentials", 401);
  return client;
}

export async function exchangeToken(params: TokenRequestParams): Promise<TokenResponse | McpTokenResponse> {
  if (params.grantType === "refresh_token") {
    const client = await authenticateClient(params);
    return rotateMcpTokens(client.clientId, params);
  }
  if (params.grantType !== "authorization_code") {
    throw new OidcError("unsupported_grant_type", "Supported grants are authorization_code and refresh_token");
  }
  if (!params.code) throw new OidcError("invalid_request", "code is required");

  const client = await authenticateClient(params);

  const record = await consumeAuthCode(params.code);
  if (!record) throw new OidcError("invalid_grant", "code is invalid, expired, or already used");
  if (!record.authorization || record.authorization.sub !== record.userId) throw new OidcError("invalid_grant", "Session provenance is unavailable");
  try { await assertUserSessionCurrent(record.authorization); await requireServiceAccess(record.userId); }
  catch { throw new OidcError("invalid_grant", "Authorizing session was revoked"); }

  if (record.clientId !== client.clientId) {
    throw new OidcError("invalid_grant", "code was issued to a different client");
  }
  if (!params.redirectUri || params.redirectUri !== record.redirectUri) {
    throw new OidcError("invalid_grant", "redirect_uri mismatch");
  }
  if (!isRedirectUriAllowed(client, record.redirectUri)) throw new OidcError("invalid_grant", "client redirect changed");
  try { await checkOidcAuthentication(client.clientId, record.userId, record.authorization.authentication, undefined, record.enterprise); }
  catch { throw new OidcError("invalid_grant", "authentication expired or authorization changed"); }

  // PKCE: code_challenge があれば code_verifier 必須。
  if (record.mcp && !record.codeChallenge) throw new OidcError("invalid_grant", "PKCE is required");
  if (record.codeChallenge) {
    if (!params.codeVerifier) throw new OidcError("invalid_grant", "code_verifier is required");
    if (!verifyPkceS256(params.codeVerifier, record.codeChallenge)) {
      throw new OidcError("invalid_grant", "PKCE verification failed");
    }
  }

  if (record.mcp) return issueMcpTokens(record, params);
  if (client.mcpOnly || client.tokenEndpointAuthMethod === "none") throw new OidcError("invalid_grant", "MCP authorization is required");

  const user = await loadClaimUser(record.userId);
  if (!user) throw new OidcError("invalid_grant", "user no longer exists");

  // 承認後に推奨を取り消していたら、その claim は渡さない。
  const scope = await withoutDeniedScopes(user.id, client.clientId, record.scope);
  const claims = buildClaims(user, scope);
  const authenticated = record.authorization.authentication;
  const ttl = Math.min(ACCESS_TOKEN_TTL_SEC, ID_TOKEN_TTL_SEC,
    record.enterprise ? record.enterprise.expiresAt - Math.floor(Date.now() / 1000) : ACCESS_TOKEN_TTL_SEC);
  if (ttl <= 0) throw new OidcError("invalid_grant", "authentication expired");
  const idToken = signIdToken(
    {
      ...claims,
      iss: config.oidcIssuer,
      aud: client.clientId,
      ...(authenticated ? { auth_time: authenticated.authTime, amr: authenticated.amr,
        cr_auth_revision: authenticated.revision } : {}),
      ...enterpriseOidcClaims(record.enterprise),
      ...(record.enterprise ? { cr_user_id: user.id } : {}),
      nonce: record.nonce,
    },
    ttl,
  );

  const accessToken = await putAccessToken({
    authorization: record.authorization,
    // access token はアカウントのセッションに束縛する (userinfo が authorization.sub と照合する)。sub は claims 側。
    userId: record.userId,
    clientId: client.clientId,
    scope,
    enterprise: record.enterprise,
  }, ttl);

  await touchLastUsed(client.clientId);
  devLog("oidc.token.issued", { clientId: client.clientId, userId: user.id, scope });

  return {
    access_token: accessToken,
    token_type: "Bearer",
    expires_in: ttl,
    id_token: idToken,
    scope: scope.join(" "),
  };
}

// ── userinfo ────────────────────────────────────────────────

export async function userinfo(accessToken: string | null): Promise<Record<string, unknown>> {
  if (!accessToken) throw AppError.unauthorized("missing access token");
  const record = await getAccessToken(accessToken);
  if (!record) throw AppError.unauthorized("invalid or expired access token");
  if (!record.authorization || record.authorization.sub !== record.userId) throw AppError.unauthorized("Session provenance is unavailable");
  await assertUserSessionCurrent(record.authorization);
  await requireServiceAccess(record.userId);
  const client = await getClientByClientId(record.clientId);
  if (!client?.isActive) throw AppError.unauthorized("OIDC client is disabled");
  await checkOidcAuthentication(record.clientId, record.userId, record.authorization.authentication, undefined, record.enterprise);
  const user = await loadClaimUser(record.userId);
  if (!user) throw AppError.unauthorized("user no longer exists");
  const scope = await withoutDeniedScopes(user.id, record.clientId, record.scope);
  return { ...buildClaims(user, scope), ...enterpriseOidcClaims(record.enterprise),
    ...(record.enterprise ? { cr_user_id: user.id } : {}),
    ...(record.authorization.authentication ? { auth_time: record.authorization.authentication.authTime,
      amr: record.authorization.authentication.amr, cr_auth_revision: record.authorization.authentication.revision } : {}) };
}

// ── discovery ───────────────────────────────────────────────

export { discoveryDocument };

/**
 * Auth REST ハンドラ (フレームワーク非依存)
 *
 * uWS の HTTP ルートから呼ばれる純粋な関数。
 * 入力: action名, body文字列, authHeader → 出力: { status, data }
 */

import bcrypt from "bcryptjs";
import { and, eq, isNull, sql } from "drizzle-orm";
import { db } from "../db/connection.js";
import * as schema from "../db/schema.js";
import {
  generateTokenPair, generateToolToken, generateProjectToken, verifyToken, verifyProjectToken, extractBearerToken, REFRESH_TOKEN_DAYS,
} from "../auth/jwt.js";
import { hashRefreshToken } from "../auth/token-hash.js";
import { isPasetoEnabled, signProjectToken } from "../auth/paseto.js";
import { checkRateLimit } from "../redis.js";
import {
  logProjectLogin,
  logProjectLoginFailed,
  logAuthEvent,
} from "../logging/auth-logger.js";
import { devLog } from "../logging/dev-logger.js";
import { issueAuthCodeForUserId } from "../auth/auth-code.js";
import { readAuthenticationEvidence } from "../lib/authentication-evidence.js";
import { resolveAuthCodeBinding } from "../auth/composite-redirect.js";
import { ConsentRequiredError, consentRequiredBody } from "../consent/gate.js";
import { AppError } from "../error.js";
import { rateLimitSubject } from "./rate-limit-subject.js";
import { beforeCredentialCheck, recordCredentialFailure } from "../auth/credential-rate-limit.js";
import { loadServiceIdentity, requireServiceAccess } from "../federation/subject.js";
import { resolveEffectiveRole } from "../federation/effective-role.js";
import { retiredLoginResult } from "../auth/retired-login.js";
import { removeAlertTarget } from "../notify/alert-targets.js";
import { actionProofStore, httpActionBinding } from "../auth/action-proof.js";
import { prepareOAuthLinkForUser } from "./oauth-handler.js";
import type { OAuthLinkProvider } from "../auth/oauth-link.js";
import { projectOnsiteRequirement } from "../project/onsite-mfa-policy.js";
import { isCurrentProjectCredential } from "../project/project-credential-state.js";
import { authorizeProjectTokenOnsite } from "../auth/project-token-onsite.js";
import { exchangeServiceCode, exchangeSelfCode } from "./composite-exchange.js";

/** 使った直後の refresh token の再提示を、盗用でなく同時の更新とみなす時間。native/src/app/auth_http.cpp と同じ値。 */
const REFRESH_CONFLICT_MS = 10_000;

function refreshConflict(): AppError {
  return AppError.withCode(409, "refresh_conflict", "This refresh token was just used. Reload the saved token and try again.");
}

interface RouteResult {
  status: string;
  data: unknown;
  cookies?: string[];
}

export interface RequestCtx {
  ip?: string;
  userAgent?: string;
  actionProof?: string;
  /** 要求元の Origin ヘッダー (Cernere 自身の画面からの交換かを確かめる) */
  origin?: string;
}

export async function handleAuthRoute(
  action: string,
  body: string,
  authHeader: string,
  ctx: RequestCtx = {},
): Promise<RouteResult> {
  devLog("auth.route", { action, ip: ctx.ip });
  switch (action) {
    // メール+パスワードの登録・ログインは廃止 (パスキーのみ)。
    // /login はサービス・ツールの client 認証も兼ねるため、そちらは残す。
    case "register": return retiredLoginResult("password");
    case "login": return clientCredentialLogin(parseBody(body), ctx);
    case "refresh": return refresh(parseBody(body));
    case "logout": return logout(parseBody(body));
    case "verify": return verify(parseBody(body), ctx);
    case "exchange": return exchangeServiceCode(parseBody(body), authHeader);
    case "exchange/self": return exchangeSelfCode(parseBody(body), ctx.origin);
    case "me": return me(authHeader);
    case "link": return linkProvider(parseBody(body), authHeader, ctx);
    case "unlink": return unlink(parseBody(body), authHeader, ctx);
    case "composite-session-code": return compositeSessionCode(parseBody(body), authHeader);
    case "project-token": return projectUserToken(parseBody(body), authHeader, ctx);
    case "project-launch-credential": return projectLaunchCredential(parseBody(body), ctx);
    case "service-token": return serviceToken(parseBody(body), ctx);
    default:
      return { status: "404 Not Found", data: { error: `Unknown auth action: ${action}` } };
  }
}

function parseBody(body: string): Record<string, unknown> {
  if (!body) return {};
  try { return JSON.parse(body); } catch { return {}; }
}

/**
 * /login の非人間経路 (tool の client_credentials / project の project_credentials)。
 * 利用者のメール+パスワードは 410 (spec/plan/2026-10-14-passkey-only-authentication.md §1)。
 */
async function clientCredentialLogin(p: Record<string, unknown>, ctx: RequestCtx): Promise<RouteResult> {
  if (p.grant_type === "client_credentials") {
    devLog("auth.login.toolClient", { clientId: p.client_id });
    return toolLogin(p.client_id as string, p.client_secret as string, ctx);
  }
  if (p.grant_type === "project_credentials") {
    devLog("auth.login.project", { clientId: p.client_id });
    return projectLogin(p.client_id as string, p.client_secret as string, ctx);
  }
  return retiredLoginResult("password");
}

async function refresh(p: Record<string, unknown>): Promise<RouteResult> {
  const rt = p.refreshToken as string | undefined;
  if (!rt) throw new Error("refreshToken is required");

  const rows = await db.select().from(schema.refreshSessions)
    .where(eq(schema.refreshSessions.refreshToken, hashRefreshToken(rt))).limit(1);
  const session = rows[0];
  if (!session) throw new Error("Unauthorized: Invalid or expired refresh token");

  // 二つの画面が同じ token をほぼ同時に送った。新しい token は渡さず、ほかの session も残す。
  if (session.rotatedAt && Date.now() - session.rotatedAt.getTime() < REFRESH_CONFLICT_MS) throw refreshConflict();

  // reuse 検出: 既にローテーション済みの refresh token が再提示された。
  // = 正規クライアントが新 token を持っているのに旧 token が使われた → 盗用の疑い。
  // 当該ユーザの全 refresh session を失効させ、 攻撃者・正規どちらも再ログインを強制する。
  if (session.rotatedAt) {
    await db.delete(schema.refreshSessions)
      .where(eq(schema.refreshSessions.userId, session.userId));
    devLog("auth.refresh.reuseDetected", { userId: session.userId });
    throw new Error("Unauthorized: Refresh token reuse detected; all sessions revoked. Please sign in again.");
  }

  if (new Date() > session.expiresAt) throw new Error("Unauthorized: Invalid or expired refresh token");

  const userRows = await db.select().from(schema.users)
    .where(eq(schema.users.id, session.userId)).limit(1);
  if (!userRows[0]) throw new Error("Unauthorized: User not found");
  if (session.authEpoch !== userRows[0].authEpoch) throw AppError.unauthorized("Refresh session was revoked");
  const authentication = readAuthenticationEvidence(session.authentication);

  if (authentication && authentication.revision !== userRows[0].mfaRevision) throw AppError.unauthorized("Authentication settings changed");
  const { accessToken, refreshToken, authEpoch } = await generateTokenPair(userRows[0].id, userRows[0].role, authentication, { authEpoch: session.authEpoch, deviceId: session.deviceId ?? undefined });
  // 旧 session は削除せず rotated_at を刻んで残す (再提示 = reuse を検出するため)。
  // expires_at を過ぎれば掃除対象。 新 session は別行として sliding expiry で発行。
  const now = new Date();
  const newExpiresAt = new Date(now.getTime() + REFRESH_TOKEN_DAYS * 24 * 60 * 60 * 1000);
  await db.transaction(async (tx) => {
    // 読んだ後にほかの要求が使っていたら、何も書かずに断る。
    const claimed = await tx.update(schema.refreshSessions).set({ rotatedAt: now })
      .where(and(eq(schema.refreshSessions.id, session.id), isNull(schema.refreshSessions.rotatedAt)))
      .returning({ id: schema.refreshSessions.id });
    if (claimed.length === 0) throw refreshConflict();
    await tx.insert(schema.refreshSessions).values({
      authEpoch, id: crypto.randomUUID(), userId: session.userId,
      refreshToken: hashRefreshToken(refreshToken), expiresAt: newExpiresAt, authentication, deviceId: session.deviceId,
    });
  });

  return { status: "200 OK", data: { accessToken, refreshToken } };
}

async function logout(p: Record<string, unknown>): Promise<RouteResult> {
  const rt = p.refreshToken as string | undefined;
  if (rt) {
    await db.delete(schema.refreshSessions)
      .where(eq(schema.refreshSessions.refreshToken, hashRefreshToken(rt)));
  }
  return { status: "200 OK", data: { message: "Logged out" } };
}

async function verify(p: Record<string, unknown>, ctx: RequestCtx): Promise<RouteResult> {
  // verify は token 文字列の有効性 oracle になりうるため rate limit を課す
  // (M-1: login/register には rate limit があるのに verify には無かった非対称を解消)。
  await checkRateLimit(`verify:${rateLimitSubject(ctx.ip)}`, 60, 60);
  const token = p.token as string;
  // プロジェクトトークンとして検証
  try {
    const claims = verifyProjectToken(token);
    // 署名が合っていても、止めた project や資格情報を出し直す前の古い token は通さない
    // (/ws/project の認証と同じ確かめ方)。
    if (!await isCurrentProjectCredential(claims.sub, claims.projectKey, claims.credentialGeneration ?? 0)) {
      return { status: "200 OK", data: { valid: false } };
    }
    const rows = await db.select().from(schema.managedProjects)
      .where(eq(schema.managedProjects.clientId, claims.sub)).limit(1);
    const project = rows[0];
    if (!project || !project.isActive) return { status: "200 OK", data: { valid: false } };
    return {
      status: "200 OK",
      data: {
        valid: true,
        tokenType: "project",
        project: { key: project.key, name: project.name, clientId: project.clientId },
      },
    };
  } catch { /* fall through to user token */ }
  // ユーザートークンとして検証
  try {
    const claims = await verifyToken(token);
    // 呼び出し元はサービス (packages/id-cache)。利用者は連携番号と主の名前で返す (account-federation §3)。
    const identity = await loadServiceIdentity(claims.sub);
    if (!identity) return { status: "200 OK", data: { valid: false } };
    return {
      status: "200 OK",
      data: {
        valid: true,
        tokenType: "user",
        user: { id: identity.subject, name: identity.displayName, email: identity.email, role: identity.role },
      },
    };
  } catch {
    return { status: "200 OK", data: { valid: false } };
  }
}

/**
 * 既存の Cernere セッション (Bearer accessToken) から、 呼び出し元サービス用の
 * composite authCode を「無操作で」発行する (silent SSO)。
 *
 * 用途: 一度 Cernere にログイン済みのユーザが EducationLab 等を開いたとき、 passkey/パスワードの
 * 再入力なしで authCode を得て `POST /api/auth/exchange` に渡せるようにする。
 *
 * 防御: (1) accessToken を検証、 (2) 送信先 `target` (origin / redirect_uri) を
 * composite 許可リストで完全一致検証 (VULNWEB-001 と同じ authority)。 いずれか失敗で 401/400。
 */
async function compositeSessionCode(
  p: Record<string, unknown>,
  authHeader: string,
): Promise<RouteResult> {
  const token = extractBearerToken(authHeader);
  if (!token) return { status: "401 Unauthorized", data: { error: "no_session" } };

  let source: Awaited<ReturnType<typeof verifyToken>>;
  try {
    source = await verifyToken(token);
  } catch {
    return { status: "401 Unauthorized", data: { error: "invalid_session" } };
  }

  const userId = source.sub;
  // 発行のたびに refresh_sessions 行が増えるため、 有効セッション保持者による
  // スパム発行を rate limit で抑止する (login/register と同じ流儀)。
  await checkRateLimit(`session-code:${userId}`, 10, 60);

  const target = typeof p.target === "string" ? p.target : "";
  if (!target) return { status: "400 Bad Request", data: { error: "target is required" } };
  const binding = await resolveAuthCodeBinding(p, {});
  if (binding.audience !== "service") throw AppError.badRequest("Service binding is required");

  // 同意が要るときは authCode を出さず consent_required を返す。呼び出し元 (popup) は consentUrl を開く。
  // 画面の無い silent SSO は対話 (popup) に切り替える (spec/interface/auth-flows.md)。
  let authCode: string | null;
  try {
    authCode = await issueAuthCodeForUserId(userId, {
      subject: { projectKey: binding.projectKey },
      authCodeBinding: binding,
      continuation: { mode: p.targetMode === "redirect" ? "redirect" : "post_message", target, state: typeof p.state === "string" ? p.state : undefined },
      channel: "browser",
    }, source);
  } catch (error) {
    if (error instanceof ConsentRequiredError) return { status: "403 Forbidden", data: consentRequiredBody(error) };
    throw error;
  }
  if (!authCode) return { status: "401 Unauthorized", data: { error: "user_not_found" } };

  devLog("auth.compositeSessionCode.issued", { userId });
  return { status: "200 OK", data: { authCode } };
}

async function me(authHeader: string): Promise<RouteResult> {
  const token = extractBearerToken(authHeader);
  if (!token) throw new Error("Unauthorized: No token provided");
  const claims = await verifyToken(token);
  const rows = await db.select().from(schema.users)
    .where(eq(schema.users.id, claims.sub)).limit(1);
  if (!rows[0]) throw new Error("Unauthorized: User not found");
  const u = rows[0];
  // passkey も独立したログイン手段なので、 連携解除 UI が「最後の1本」を
  // 正しく判定できるよう有無を返す (server 側 unlink の判定と同じ集合)。
  const passkeyRows = await db.select({ count: sql<number>`count(*)` }).from(schema.passkeys)
    .where(and(eq(schema.passkeys.userId, u.id), isNull(schema.passkeys.revokedAt)));
  return {
    status: "200 OK",
    data: {
      // role は有効な role (連携していれば主の role、account-federation §3.1)。
      id: u.id, name: u.displayName, email: u.email, role: await resolveEffectiveRole(u.id, u.role),
      hasGoogleAuth: !!u.googleId, hasGitHubAuth: !!u.githubId,
      hasDiscordAuth: !!u.discordId, discordUsername: u.discordUsername ?? null,
      hasPassword: !!u.passwordHash,
      hasPasskey: Number(passkeyRows[0]?.count ?? 0) > 0,
      googleScopes: u.googleScopes ?? [],
    },
  };
}

async function linkProvider(
  p: Record<string, unknown>,
  authHeader: string,
  ctx: RequestCtx,
): Promise<RouteResult> {
  const token = extractBearerToken(authHeader);
  if (!token) throw new Error("Unauthorized: No token provided");
  const provider = p.provider;
  if (provider !== "github" && provider !== "google" && provider !== "discord") {
    throw AppError.badRequest("Unsupported OAuth provider");
  }

  const claims = await verifyToken(token);
  const users = await db.select({ id: schema.users.id }).from(schema.users)
    .where(eq(schema.users.id, claims.sub)).limit(1);
  if (!users[0]) throw new Error("Unauthorized: User not found");

  await requireCredentialChangeProofIfAvailable(
    claims.sub,
    token,
    ctx.actionProof,
    "oauth.link",
    provider,
  );
  await checkRateLimit(`oauth-link:${claims.sub}`, 20, 60);
  const start = await prepareOAuthLinkForUser(provider as OAuthLinkProvider, claims.sub);
  return {
    status: "200 OK",
    data: { authorizationUrl: start.authorizationUrl },
    cookies: [start.csrfCookie],
  };
}

async function unlink(p: Record<string, unknown>, authHeader: string, ctx: RequestCtx): Promise<RouteResult> {
  const token = extractBearerToken(authHeader);
  if (!token) throw new Error("Unauthorized: No token provided");
  const provider = p.provider;
  if (provider !== "github" && provider !== "google" && provider !== "discord") {
    throw new AppError(400, "Unsupported OAuth provider");
  }
  const claims = await verifyToken(token);
  const rows = await db.select().from(schema.users).where(eq(schema.users.id, claims.sub)).limit(1);
  const user = rows[0];
  if (!user) throw new Error("Unauthorized: User not found");

  await requireCredentialChangeProofIfAvailable(
    user.id,
    token,
    ctx.actionProof,
    "oauth.unlink",
    provider,
  );

  // OAuth 連携はログイン手段ではない (パスキーのみ)。外してもログインには影響しないが、
  // ログイン通知の宛先は外し、外す前の宛先に最後の通知を残す (SPEC-LOGIN-ALERT)。
  const now = new Date();
  await db.transaction(async (tx) => {
    if (provider === "github") {
      await tx.update(schema.users).set({ githubId: null, updatedAt: now }).where(eq(schema.users.id, user.id));
    } else if (provider === "google") {
      await removeAlertTarget(tx, user.id, "google");
      await tx.update(schema.users).set({
        googleId: null, googleVerifiedEmail: null, googleAccessToken: null, googleRefreshToken: null, googleTokenExpiresAt: null, googleScopes: null, updatedAt: now,
      }).where(eq(schema.users.id, user.id));
    } else {
      await removeAlertTarget(tx, user.id, "discord");
      await tx.update(schema.users).set({ discordId: null, discordUsername: null, updatedAt: now })
        .where(eq(schema.users.id, user.id));
    }
  });
  // link と同じく解除も監査対象 (RULE.md Step 8)。
  logAuthEvent({ event: "user.oauth", userId: user.id, provider, linked: false, ip: ctx.ip, userAgent: ctx.userAgent });
  return { status: "200 OK", data: { ok: true } };
}

async function requireCredentialChangeProofIfAvailable(
  userId: string,
  bearerToken: string,
  proof: string | undefined,
  action: "oauth.link" | "oauth.unlink",
  provider: OAuthLinkProvider,
): Promise<boolean> {
  const passkeys = await db.select({ id: schema.passkeys.id }).from(schema.passkeys)
    .where(and(eq(schema.passkeys.userId, userId), isNull(schema.passkeys.revokedAt))).limit(1);
  if (passkeys.length === 0) return false;
  await actionProofStore.consume(proof, {
    userId,
    binding: httpActionBinding(bearerToken),
    action,
    resource: provider,
  });
  return true;
}

/**
 * POST /api/auth/project-token  — 「ログイン中ユーザ × 指定 project」 の per-call token を発行。
 *
 * リクエスト:
 *   Authorization: Bearer <user accessToken>
 *   body: { project_key: "memoria-hub" }   (project_id でも可: 後方互換)
 *
 * 戻り値:
 *   { tokenType: "user_for_project", accessToken, expiresIn, projectKey, userId }
 *
 * 設計意図:
 *   ・呼び出し元 (Memoria local backend など) は **自分用の long-lived secret を持たない**。
 *     ログイン中ユーザの user JWT を借りて、 各 project に対する short-lived token を都度発行する。
 *   ・返した token は呼び出し元 process の memory のみに保持される想定。 disk / Excubitor Vault
 *     には残さない。 user/AI も値を見ない (HTTPS+memory 経由でのみ流通)。
 *   ・token は **PASETO Ed25519 (aud=hub_url 必須)** で署名する。 project 側 (Hub) は
 *     `/.well-known/cernere-public-key` の公開鍵でローカル検証する。 旧 HS256 共有鍵
 *     fallback は鍵横展開 + aud 無し横断偽造のリスクのため撤去済み。
 */
async function projectUserToken(
  p: Record<string, unknown>,
  authHeader: string,
  ctx: RequestCtx,
): Promise<RouteResult> {
  const token = extractBearerToken(authHeader);
  if (!token) throw new Error("Unauthorized: No token provided");
  const claims = await verifyToken(token);
  // サービスへの user×project token は許可済みのユーザーにだけ出す (許可制 案 A。連携していれば主の許可状態)。
  await requireServiceAccess(claims.sub);

  const projectKey = (p.project_key as string | undefined) ?? (p.project_id as string | undefined);
  if (!projectKey || typeof projectKey !== "string") {
    throw new Error("project_key is required");
  }

  await checkRateLimit(`project_user_token:${claims.sub}:${projectKey}`, 60, 60);

  const rows = await db.select().from(schema.managedProjects)
    .where(eq(schema.managedProjects.key, projectKey)).limit(1);
  const project = rows[0];
  if (!project || !project.isActive) {
    throw new Error(`project '${projectKey}' not found or inactive`);
  }

  // sub は連携番号、role・表示名は主のもの (account-federation §3)。
  const identity = await loadServiceIdentity(claims.sub);
  if (!identity) throw new Error("Unauthorized: User not found");
  const userRows = await db.select().from(schema.users)
    .where(eq(schema.users.id, identity.primaryUserId)).limit(1);
  if (!userRows[0]) throw new Error("Unauthorized: User not found");
  const user = { ...userRows[0], id: identity.subject };

  // hub_url (= 受け取る service の URL) を PASETO の aud claim に入れる。 これは
  // confused-deputy 防御の要 (「service A 向け token を service B が受理」を防ぐ) なので
  // **必須**。 旧 HS256 fallback は撤去したため、 未指定/PASETO 未設定は fail-closed。
  const hubUrl = typeof p.hub_url === "string" ? p.hub_url.trim() : "";
  const displayName = (user.displayName ?? user.login ?? "").trim() || `user-${user.id.slice(0, 8)}`;

  // fail-closed: aud 無し token は横断偽造を許すため、 hub_url を必須にする (400)。
  if (!hubUrl) {
    throw new Error("hub_url is required for project-token (HS256 fallback removed; aud is mandatory)");
  }
  // fail-closed: PASETO 署名鍵が未設定なら暗黙降格せず明示的に拒否する (= 設定不備の
  // 無言フォールバック禁止 RULE §7.1)。 サーバ構成エラーなので 500 扱い。
  if (!isPasetoEnabled()) {
    throw new Error(
      "project-token signing unavailable: PASETO keys not configured (set CERNERE_PASETO_SECRET_KEY / _PUBLIC_KEY)",
    );
  }

  const tokenTtl = 15 * 60;
  const onsiteChallenge = await authorizeProjectTokenOnsite({
    userId: claims.sub,
    bearerToken: token,
    projectKey: project.key,
    requirement: await projectOnsiteRequirement(project.key),
    mfaToken: typeof p.mfaToken === "string" ? p.mfaToken : undefined,
  });
  if (onsiteChallenge) {
    return { status: "403 Forbidden", data: { error: "onsite_mfa_required", ...onsiteChallenge } };
  }
  const accessToken = await signProjectToken({
    userId: user.id,
    projectKey: project.key,
    role: user.role,
    displayName,
    audience: hubUrl,
    ttlSec: tokenTtl,
  });
  devLog("auth.projectUserToken.issue", {
    userId: user.id, projectKey: project.key, audience: hubUrl, ip: ctx.ip, alg: "EdDSA",
  });
  return {
    status: "200 OK",
    data: {
      tokenType: "user_for_project",
      accessToken,
      expiresIn: tokenTtl,
      projectKey: project.key,
      userId: user.id,
      displayName,
      audience: hubUrl,
      alg: "EdDSA",
    },
  };
}

async function toolLogin(clientId: string | undefined, clientSecret: string | undefined, ctx: RequestCtx): Promise<RouteResult> {
  if (!clientId || !clientSecret) throw new Error("client_id and client_secret are required");
  // projectLogin と同じ枠で数える。数えないと client_secret を回数の制限なく試せる (auth/credential-rate-limit.ts)。
  await beforeCredentialCheck("tool_login", clientId, ctx.ip);
  const rows = await db.select().from(schema.toolClients)
    .where(eq(schema.toolClients.clientId, clientId)).limit(1);
  const tc = rows[0];
  if (!tc || !tc.isActive) {
    await recordCredentialFailure("tool_login", clientId, ctx.ip);
    throw new Error("Unauthorized: Invalid client credentials");
  }
  const valid = await bcrypt.compare(clientSecret, tc.clientSecretHash);
  if (!valid) {
    await recordCredentialFailure("tool_login", clientId, ctx.ip);
    throw new Error("Unauthorized: Invalid client credentials");
  }
  const scopes = (tc.scopes as string[]) ?? [];
  const accessToken = generateToolToken(tc.id, tc.ownerUserId, scopes);
  await db.update(schema.toolClients).set({ lastUsedAt: new Date() })
    .where(eq(schema.toolClients.id, tc.id));
  return {
    status: "200 OK",
    data: { tokenType: "tool", accessToken, expiresIn: 3600, client: { id: tc.id, name: tc.name, clientId: tc.clientId, ownerUserId: tc.ownerUserId, scopes, isActive: tc.isActive } },
  };
}

async function projectLogin(clientId: string | undefined, clientSecret: string | undefined, ctx: RequestCtx): Promise<RouteResult> {
  if (!clientId || !clientSecret) {
    logProjectLoginFailed(clientId, "missing credentials", ctx);
    throw new Error("client_id and client_secret are required");
  }
  // client_id 単独で数えると、client_id を知る第三者が失敗要求で本物のサービスを締め出せる (auth/credential-rate-limit.ts)。
  await beforeCredentialCheck("project_login", clientId, ctx.ip);
  const rows = await db.select().from(schema.managedProjects)
    .where(eq(schema.managedProjects.clientId, clientId)).limit(1);
  const project = rows[0];
  if (!project || !project.isActive) {
    await recordCredentialFailure("project_login", clientId, ctx.ip);
    logProjectLoginFailed(clientId, "invalid credentials or project inactive", ctx);
    throw new Error("Unauthorized: Invalid project credentials");
  }
  const valid = await bcrypt.compare(clientSecret, project.clientSecretHash);
  if (!valid) {
    await recordCredentialFailure("project_login", clientId, ctx.ip);
    logProjectLoginFailed(clientId, "invalid credentials", ctx);
    throw new Error("Unauthorized: Invalid project credentials");
  }
  const accessToken = generateProjectToken(
    project.clientId,
    project.key,
    project.credentialGeneration,
  );
  logProjectLogin(project.key, project.clientId, ctx);
  return {
    status: "200 OK",
    data: {
      tokenType: "project",
      accessToken,
      expiresIn: 3600,
      project: {
        key: project.key,
        name: project.name,
        clientId: project.clientId,
        isActive: project.isActive,
      },
    },
  };
}

/**
 * POST /api/auth/service-token — ユーザ不在の service 間呼び出し用 token を発行 (P2)。
 *
 * body: { client_id, client_secret, target_project_key }
 * sub / aud / scope は body から受け取らず登録情報から解決する (project/service-token-issuer.ts)。
 */
async function serviceToken(p: Record<string, unknown>, ctx: RequestCtx): Promise<RouteResult> {
  const clientId = typeof p.client_id === "string" ? p.client_id : "";
  const clientSecret = typeof p.client_secret === "string" ? p.client_secret : "";
  const targetProjectKey = typeof p.target_project_key === "string" ? p.target_project_key.trim() : "";
  if (!clientId || !clientSecret || !targetProjectKey) {
    throw AppError.badRequest("client_id, client_secret, and target_project_key are required");
  }
  await beforeCredentialCheck("service_token", clientId, ctx.ip);

  const { issueServiceToken } = await import("../project/service-token-issuer.js");
  let issued;
  try {
    issued = await issueServiceToken({ clientId, clientSecret, targetProjectKey });
  } catch (err) {
    if (err instanceof AppError && err.statusCode === 401) {
      await recordCredentialFailure("service_token", clientId, ctx.ip);
      logProjectLoginFailed(clientId, "invalid service-token credentials", ctx);
    }
    throw err;
  }
  const { callerProjectKey, ...data } = issued;
  devLog("auth.serviceToken.issue", {
    projectKey: callerProjectKey, subject: data.subject, audience: data.audience, scope: data.scope, ip: ctx.ip,
  });
  return { status: "200 OK", data };
}

/** Excubitor等の認可済launcherが、target projectの起動credentialを毎回発行する。 */
async function projectLaunchCredential(
  p: Record<string, unknown>,
  ctx: RequestCtx,
): Promise<RouteResult> {
  const clientId = p.client_id as string | undefined;
  const clientSecret = p.client_secret as string | undefined;
  const targetProjectKey = p.target_project_key as string | undefined;
  const launchId = p.launch_id as string | undefined;
  const targetClientSecret = p.target_client_secret as string | undefined;
  if (!clientId || !clientSecret || !targetProjectKey || !launchId || !targetClientSecret) {
    throw new Error(
      "client_id, client_secret, target_project_key, launch_id, and target_client_secret are required",
    );
  }

  await beforeCredentialCheck("project_launch_credential", clientId, ctx.ip);
  const rows = await db.select().from(schema.managedProjects)
    .where(eq(schema.managedProjects.clientId, clientId)).limit(1);
  const issuer = rows[0];
  if (!issuer || !issuer.isActive || !await bcrypt.compare(clientSecret, issuer.clientSecretHash)) {
    await recordCredentialFailure("project_launch_credential", clientId, ctx.ip);
    logProjectLoginFailed(clientId, "invalid launch issuer credentials", ctx);
    throw new Error("Unauthorized: Invalid project credentials");
  }

  const { issueProjectLaunchCredential } = await import("../project/launch-credentials.js");
  const credential = await issueProjectLaunchCredential(
    issuer.key,
    targetProjectKey,
    launchId,
    targetClientSecret,
  );
  devLog("auth.projectLaunchCredential.issued", {
    issuerProjectKey: issuer.key,
    targetProjectKey,
    launchId,
    idempotent: credential.idempotent,
  });
  return { status: "201 Created", data: credential };
}

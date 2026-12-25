import { verifyAuthenticationResponse, verifyRegistrationResponse } from "../auth/verify-embedded-webauthn.js";
/**
 * Passkey (WebAuthn / FIDO2) REST ハンドラ
 *
 * 対応する認証器:
 *   - iOS / iPadOS : Face ID / Touch ID (iCloud Keychain で同期される passkey)
 *   - macOS        : Touch ID (Safari) / Chrome ProfileSync
 *   - Windows      : Windows Hello (顔/指紋/PIN)
 *   - Android      : 指紋/顔 (Google Password Manager で同期)
 *
 * 物理キー (YubiKey 等) や同期パスキーも含む WebAuthn 認証器を利用できる。
 *
 * 外部 API は一切不要 — ブラウザ <-> Cernere サーバの直接やり取り。
 *
 * 主なエンドポイント (= 登録 / ログインの begin/finish のペア):
 *   POST /api/auth/passkey/register-begin   (要 認証, 任意の nickname を受ける)
 *   POST /api/auth/passkey/register-finish  (要 認証, ブラウザ署名を verify)
 *   POST /api/auth/passkey/login-begin      (未認証, optional email)
 *   POST /api/auth/passkey/login-finish     (未認証, ブラウザ署名を verify → JWT 発行)
 *   POST /api/auth/passkey/signup-begin     (未認証, name 必須 / email 任意 → 新規登録 options)
 *   POST /api/auth/passkey/signup-finish    (未認証, verify → users+passkeys 作成 → JWT 発行)
 *   POST /api/auth/passkey/composite-login-finish  (未認証, verify → authCode 発行)
 *   POST /api/auth/passkey/composite-signup-finish (未認証, verify → 作成 → authCode 発行)
 * composite-* は埋め込み SDK / popup 用。 同じ 4 ceremony は project WS の
 * `auth.passkey-*` (executePasskeyCompositeAction) からも呼べる。
 *
 * challenge は Redis に保存して TTL 5 分。 同一ユーザは concurrent な
 * register/login を 1 件しか持てない (= 後勝ち)。
 */

import crypto from "node:crypto";
import { and, eq, inArray, isNull, sql } from "drizzle-orm";
import {
  generateRegistrationOptions,
  generateAuthenticationOptions,
} from "@simplewebauthn/server";
import type {
  RegistrationResponseJSON,
  AuthenticationResponseJSON,
  AuthenticatorTransportFuture,
} from "@simplewebauthn/server";
import { z } from "zod";

import { config } from "../config.js";
import { db } from "../db/connection.js";
import * as schema from "../db/schema.js";
import { compositeDeviceProof, readDevicePublicKey, trustedDeviceContext } from "../auth/composite-device-proof.js";
import { redis, checkRateLimit } from "../redis.js";
import { generateAccessToken, generateTokenPair, verifyToken, REFRESH_TOKEN_DAYS } from "../auth/jwt.js";
import { completedAuthentication } from "../lib/authentication-evidence.js";
import { handlePasskeyRecovery } from "./passkey-recovery-handler.js";
import { hashRefreshToken } from "../auth/token-hash.js";
import {
  issueDeviceCredential,
} from "../auth/device-credential.js";
import { buildDeviceCookie } from "../auth/device-cookie.js";
import { assertDeviceOrigin } from "../auth/device-origin.js";
import { issueAuthCode } from "../auth/auth-code.js";
import { resolveAuthCodeBinding } from "../auth/composite-redirect.js";
import type { AuthCodeBinding } from "../auth/auth-code-store.js";
import { PasskeyLoginChallengeStore, type PasskeyLoginIntent } from "../auth/passkey-login-challenge.js";
import { ConsentRequiredError, consentRequiredBody, type ServiceConsentRequest } from "../consent/gate.js";
import { logUserLogin, logUserLoginFailed, logUserRegister } from "../logging/auth-logger.js";
import { devError, devLog } from "../logging/dev-logger.js";
import { EXPORT_SCOPES, requireExportAuth } from "./export-auth.js";
import { actionProofStore, httpActionBinding } from "../auth/action-proof.js";
import {
  CERNERE_ORIGINS,
  CHALLENGE_TTL_SEC,
  assertionOrigins,
  REGISTRATION_AUTHENTICATOR_SELECTION,
  RP_ID,
  RP_NAME,
} from "../auth/webauthn-policy.js";
import {
  passkeyAnonymousRateLimitScope,
  passkeyLoginRateLimits,
} from "../auth/passkey-rate-limit.js";
import { passkeyLoginDecoy } from "../auth/passkey-login-decoy.js";
import { rateLimitSubject, wideRateLimitSubject } from "./rate-limit-subject.js";
import { publicPasskeyCompositeError } from "../auth/passkey-public-error.js";
import { AppError } from "../error.js";
import { requireServiceAccess } from "../federation/subject.js";
import { resolveEffectiveRole } from "../federation/effective-role.js";
import { summarizeUserAgent } from "../lib/user-agent-summary.js";
import { recordSecurityEvent } from "../notify/security-events.js";
import { applyVenueSignup, precheckVenueSignup } from "../auth/venue-registration-signup.js";
import { applyVobSignup, notifyVobPendingSignup, precheckVobSignup, type VobSignupPlan } from "../vob/vob-registration-signup.js";
import { logAuthEvent } from "../logging/auth-logger.js";
import { requireUserId } from "./bearer-user.js";
import { RECOVERY_CODE_ACTIONS, handleRecoveryCodeRoute } from "./recovery-code-handler.js";
import {
  approvePairing,
  beginPairingRegistration,
  createDevicePairing,
  finishPairingRegistration,
  getPairingStatus,
  pairingApprovalResource,
  pairingCandidateId,
  rejectPairing,
} from "../auth/device-pairing.js";

interface RouteResult { status: string; data: unknown; cookies?: string[] }
export interface RequestCtx {
  deviceIp?: string;
  ip?: string;
  userAgent?: string;
  hostname?: string;
  origin?: string;
  /**
   * project WS (埋め込み SDK → サービス backend → Cernere) 経由の呼び出しでは、
   * 認証成立時に project_data_<key> の行を確保するために projectKey を載せる。
   * REST 直叩きでは undefined。
   */
  projectKey?: string;
  /**
   * project WS のみ: サービスが観測した利用者の接続元 (rate-limit-subject 済み)。サービスが自由に
   * 決められるので、そのサービス自身の枠を利用者ごとに分けるためだけに使う (auth/passkey-rate-limit.ts)。
   */
  clientHint?: string;
}


// 登録とログインを区別しない入口 (SPEC-PASSKEY-CONTINUE)。名前は初回ログインの後に入れ
// (SPEC-DISPLAY-NAME-DEFERRED)、メールは登録時に集めない (SPEC-EMAIL-OPTIONAL-MFA)。
// 旧クライアントが name/email を送ってきたら黙って捨てず 400 にする。
const signupBeginSchema = z.object({ venueChallengeId: z.string().uuid().optional() }).strict();

/** 名前を入れる前の表示名の出所。画面はこの値のユーザーを名前入力へ送る。 */
export const DISPLAY_NAME_SOURCE_UNSET = "unset";

const signupFinishSchema = z.object({
  signupId: z.string().uuid(),
  response: z.unknown(),
  /**
   * 引き継ぎ (spec/plan/2026-10-15-account-federation-design.md §4.1-4): 承認済みの引き継ぎ要求で
   * この端末用のアカウントを作り、同じトランザクションで承認者の連携へ加える。
   */
  federation: z.object({ requestId: z.string().uuid(), deviceSecret: z.string().min(16).max(512) }).strict().optional(),
  /**
   * 会場ネットワーク限定の新規登録 (spec/feature/venue-network-registration.md §6): 会場確認済みの challenge。
   * 指定なしは会場外 (例外、pending)。指定ありで無効なら 422 venue_challenge_invalid で何も作らない。
   */
  venueChallengeId: z.string().uuid().optional(),
  /**
   * V.O.B の Discord 発行トークン (spec/feature/vob-discord-registration.md §1)。
   * 会場確認・引き継ぎとは同時に指定できない。無効なら 422 vob_token_invalid で何も作らない。
   */
  vobToken: z.string().min(20).max(200).regex(/^[A-Za-z0-9_-]+$/).optional(),
}).strict();

/** 連携で作ったアカウントの表示名の出所。名前は主のものを使うので名前入力へ送らない。 */
export const DISPLAY_NAME_SOURCE_FEDERATION = "federation";

interface PendingPasskeySignup {
  challenge: string;
  userId: string;
}

export async function handlePasskeyRoute(
  action: string,
  body: string,
  authHeader: string,
  ctx: RequestCtx = {},
  query: string = "",
  actionProof: string = "",
): Promise<RouteResult> {
  devLog("passkey.route", { action, ip: ctx.ip });
  if (RECOVERY_CODE_ACTIONS.has(action)) {
    return handleRecoveryCodeRoute(action, parseBody(body), authHeader, actionProof, ctx);
  }
  switch (action) {
    case "recovery-begin": case "recovery-finish": return handlePasskeyRecovery(action, parseBody(body), ctx.ip);
    case "signup-begin":    return signupBegin(parseBody(body), ctx);
    case "signup-finish":   return signupFinish(parseBody(body), ctx);
    case "register-begin":  return registerBegin(authHeader, actionProof);
    case "register-finish": return registerFinish(authHeader, parseBody(body));
    case "login-begin":     return loginBegin(parseBody(body), ctx);
    case "composite-login-begin": return compositeLoginBegin(parseBody(body), ctx);
    case "login-finish":    return loginFinish(parseBody(body), ctx);
    /* composite (= popup-based SSO) からの passkey verify。 通常の login-finish と違い、
     * JWT を直接返さず authCode (= Redis 1-shot ticket) を発行する。 親サービスは
     * postMessage で受け取り、 自分の backend 経由で /api/auth/exchange して
     * service_token を得る。 */
    case "device-proof-begin":
    case "device-proof-finish": {
      const p = parseBody(body);
      const binding = await resolveAuthCodeBinding(p, ctx);
      if (binding.audience !== "service") throw AppError.badRequest("Service request required");
      try {
        const data = await compositeDeviceProof(action === "device-proof-begin" ? "begin" : "finish", p, ctx, binding);
        return { status: "200 OK", data };
      } catch (error) {
        if (error instanceof ConsentRequiredError) return { status: "403 Forbidden", data: consentRequiredBody(error) };
        throw error;
      }
    }
    case "composite-login-finish": return compositeLoginFinish(parseBody(body), ctx);
    /* 埋め込み SDK からのパスキー新規登録。 signup-finish と同じ検証・作成を行うが
     * JWT ではなく authCode を返し、 呼び出し元サービスが exchange で受け取る。 */
    case "composite-signup-finish": return compositeSignupFinish(parseBody(body), ctx);
    /* 別端末の追加 (SPEC-DEVICE-PAIRING): 元端末が QR を出し、読んだ端末のキーは候補として
     * 保留する。元端末が照合番号を確かめて承認したときだけ有効になる。 */
    case "device-link":             return pairingCreate(authHeader);
    case "device-register-begin":   return pairingRegisterBegin(parseBody(body), ctx);
    case "device-register-finish":  return pairingRegisterFinish(parseBody(body), ctx);
    case "device-pairing-status":   return pairingStatus(authHeader, parseBody(body));
    case "device-pairing-approve":  return pairingApprove(authHeader, parseBody(body), actionProof);
    case "device-pairing-reject":   return pairingReject(authHeader, parseBody(body));
    case "list":            return listPasskeys(authHeader);
    case "delete":          return deletePasskey(authHeader, parseBody(body), actionProof);
    /* Ostiarius 等の会場ゲートウェイがオフライン検証用に、 登録済み passkey の
     * 公開鍵を bulk 取得する。 admin (= users.role==='admin') か service (project token)
     * のみ。 秘密情報は返さない (公開鍵のみ)。 CONTRACTS.md §2 参照。 */
    case "export":          return exportPasskeys(authHeader, query);
    default:
      return { status: "404 Not Found", data: { error: `Unknown passkey action: ${action}` } };
  }
}

function parseBody(body: string): Record<string, unknown> {
  if (!body) return {};
  try { return JSON.parse(body); } catch { return {}; }
}

/**
 * project WS 経由で認証が成立したとき、 composite login と同じく project_data_<key>
 * の行を確保する。 REST (projectKey 無し) では何もしない。
 * project/service は http 層を import しているため、 循環を避けて動的 import する。
 */
async function ensureProjectRowForComposite(userId: string, ctx: RequestCtx): Promise<void> {
  if (!ctx.projectKey) return;
  const { ensureUserProjectRow } = await import("../project/service.js");
  await ensureUserProjectRow(userId, ctx.projectKey);
}

/** project WS (`auth.passkey-*`) から呼べる passkey ceremony の集合。 */
export type PasskeyCompositeAction =
  | "passkey-login-begin"
  | "passkey-login-finish"
  | "passkey-signup-begin"
  | "passkey-signup-finish";

export const PASSKEY_COMPOSITE_ACTIONS: readonly PasskeyCompositeAction[] = [
  "passkey-login-begin",
  "passkey-login-finish",
  "passkey-signup-begin",
  "passkey-signup-finish",
];

export function isPasskeyCompositeAction(action: string): action is PasskeyCompositeAction {
  return (PASSKEY_COMPOSITE_ACTIONS as readonly string[]).includes(action);
}

/**
 * 埋め込み SDK (<CompositeLogin>) がサービス backend → project WS 経由で passkey
 * ceremony を回すためのエントリポイント。 finish 系は JWT ではなく authCode を返す
 * (REST の composite-*-finish と同じ契約)。
 */
export async function executePasskeyCompositeAction(
  action: PasskeyCompositeAction,
  payload: Record<string, unknown>,
  ctx: RequestCtx,
): Promise<unknown> {
  try {
    // 新規作成は Cr origin の popup でだけ行う。サービス backend を経由させない
    // (オンボーディングとリカバリー QR を埋め込み先に通さないため。SPEC-PASSKEY-CONTINUE)。
    if (action === "passkey-signup-begin" || action === "passkey-signup-finish") {
      throw AppError.withCode(410, "signup_moved_to_popup", "Create the account in the Cernere sign-in window");
    }
    switch (action) {
      case "passkey-login-begin":   return (await compositeLoginBegin(payload, ctx)).data;
      case "passkey-login-finish":  return (await compositeLoginFinish(payload, ctx)).data;
    }
  } catch (error) {
    const publicError = publicPasskeyCompositeError(error);
    if (publicError !== error) {
      devError("passkey.composite.internalFailure", error, { action, projectKey: ctx.projectKey });
    }
    throw publicError;
  }
}


/**
 * 生きている passkey だけを対象にする述語 (§7.1)。
 *
 * 削除を hard delete から論理失効へ移したので、 login / list /
 * excludeCredentials / counter update / export の全 query に共通適用する。
 * 1 箇所でも漏らすと、 失効させたはずの資格情報がそこだけ通ってしまう。
 */
function activePasskeysOf(userId: string) {
  return and(eq(schema.passkeys.userId, userId), isNull(schema.passkeys.revokedAt));
}

function challengeKey(prefix: string, id: string): string {
  return `passkey:challenge:${prefix}:${id}`;
}

function signupKey(signupId: string): string {
  return `passkey:signup:${signupId}`;
}

// export 用の認可 (admin / service token) は他の export ルートとも共有するため
// ./export-auth.ts に切り出し済み (requireExportAuth を import して使う)。

// ─── REGISTER ─────────────────────────────────────────────────────

/**
 * パスワードを作らず、最初の passkey をそのアカウントの認証資格情報として登録する。
 * ユーザー行は WebAuthn 検証が成功するまで作成しないため、途中離脱したアカウントを残さない。
 */
async function signupBegin(p: Record<string, unknown>, ctx: RequestCtx): Promise<RouteResult> {
  const parsed = signupBeginSchema.safeParse(p);
  if (!parsed.success) throw AppError.badRequest("Passkey sign-up takes no name or email; set your name after signing in");
  // アカウント量産の上限。IP を変えて回す相手には広いまとまり (IPv4 /24・IPv6 /48) で効かせる。
  // 全体で 1 枠にすると 1 人で全員の登録を止められるので、全体は非常止めとして桁を上げる。
  await checkRateLimit(`passkey-signup:wide:${wideRateLimitSubject(ctx.ip)}`, 300, 600);
  await checkRateLimit("passkey-signup:global", 3000, 600);
  // 会場の Wi-Fi では大勢が同じ接続元になる。会場の確認が済んだ人は、接続元ではなく確認 1 件ごとに数える。
  const venue = await precheckVenueSignup(parsed.data.venueChallengeId);
  const subject = venue.kind === "venue" ? `venue:${parsed.data.venueChallengeId?.toLowerCase()}` : passkeyAnonymousRateLimitScope(ctx);
  await checkRateLimit(`passkey-signup:${subject}`, 5, 600);

  const userId = crypto.randomUUID();
  // 認証器のアカウント選択に出る名前。利用者の名前はまだ無いので、ID の先頭で区別できるようにする。
  const authenticatorLabel = `Cernere ${userId.slice(0, 8)}`;
  const signupId = crypto.randomUUID();
  const options = await generateRegistrationOptions({
    rpName: RP_NAME,
    rpID: RP_ID,
    userName: authenticatorLabel,
    userDisplayName: authenticatorLabel,
    userID: new TextEncoder().encode(userId),
    attestationType: "none",
    excludeCredentials: [],
    authenticatorSelection: REGISTRATION_AUTHENTICATOR_SELECTION,
  });
  const pending: PendingPasskeySignup = {
    challenge: options.challenge,
    userId,
  };
  await redis.set(signupKey(signupId), JSON.stringify(pending), "EX", CHALLENGE_TTL_SEC);
  return { status: "200 OK", data: { signupId, options } };
}

/** WebAuthn 検証を通ってアカウントが作成された結果。 発行物 (JWT / authCode) は呼び出し側が決める。 */
interface SignedUpAccount {
  userId: string;
  role: string;
  /** venue = 会場 LAN 経由 (active) / outside_venue = 会場外 (pending) / null = 引き継ぎで作った端末用アカウント */
  registrationOrigin: "venue" | "outside_venue" | "discord_vob" | null;
}

/** ユーザ作成トランザクション内で追加処理 (refresh session の挿入等) を差し込む口。 */
type SignupTx = Parameters<Parameters<typeof db.transaction>[0]>[0];

/**
 * パスワードを作らず、最初の passkey をそのアカウントの認証資格情報として登録する。
 * ユーザー行は WebAuthn 検証が成功するまで作成しないため、途中離脱したアカウントを残さない。
 *
 * REST (JWT 返却) と composite (authCode 返却) の両 finish が共有する本体。
 * `withinTx` はユーザ・passkey 挿入と同じトランザクションで走る (原子性を保つため)。
 */
async function finalizePasskeySignup(
  p: Record<string, unknown>,
  ctx: RequestCtx,
  withinTx?: (tx: SignupTx, account: SignedUpAccount) => Promise<void>,
): Promise<SignedUpAccount> {
  const parsed = signupFinishSchema.safeParse(p);
  if (!parsed.success) throw new Error("signupId and response are required");
  const response = parsed.data.response as RegistrationResponseJSON;
  // 引き継ぎは承認済みの既存アカウントへ端末を足す経路で、新規の登録経路 (会場 / 会場外) に当たらない。
  if (parsed.data.federation && parsed.data.venueChallengeId) {
    throw AppError.badRequest("A sign-in transfer does not take a venue check");
  }
  if (parsed.data.vobToken && (parsed.data.federation || parsed.data.venueChallengeId)) {
    throw AppError.badRequest("A V.O.B registration link does not take a venue check or a sign-in transfer");
  }
  // ceremony を消費する前に無効な V.O.B トークン・会場確認を弾く (端末は指定を外して選び直せる)。
  const vob: VobSignupPlan | null = parsed.data.vobToken ? await precheckVobSignup(parsed.data.vobToken) : null;
  const venue = parsed.data.federation || vob ? null : await precheckVenueSignup(parsed.data.venueChallengeId);

  // GETDEL により、成功・失敗を問わず ceremony は一度だけ検証できる。
  const rawPending = await redis.getdel(signupKey(parsed.data.signupId));
  if (!rawPending) throw new Error("Challenge expired or missing - please retry");
  const pending = JSON.parse(rawPending) as PendingPasskeySignup;

  const verification = await verifyRegistrationResponse({
    response,
    expectedChallenge: pending.challenge,
    expectedOrigin: CERNERE_ORIGINS,
    expectedRPID: RP_ID,
    requireUserVerification: true,
  });
  if (!verification.verified || !verification.registrationInfo) {
    throw new Error("Passkey registration failed verification");
  }

  const info = verification.registrationInfo;
  const credential = info.credential;
  const now = new Date();
  // 先着の公開 signup に管理権限を渡さない。admin は bootstrap-admin で明示的に付ける
  // (SPEC-ADMIN-BOOTSTRAP)。
  const role = "general";
  const account: SignedUpAccount = { userId: pending.userId, role, registrationOrigin: null };
  let venuePlaceId: string | null = null;
  let vobPending = false;

  await db.transaction(async (tx) => {
    await tx.insert(schema.users).values({
      id: pending.userId,
      login: "",
      displayName: "",
      displayNameSource: DISPLAY_NAME_SOURCE_UNSET,
      email: null,
      role,
      passwordHash: null,
      createdAt: now,
      updatedAt: now,
    });
    await tx.insert(schema.passkeys).values({
      id: crypto.randomUUID(),
      userId: pending.userId,
      credentialId: credential.id,
      publicKey: Buffer.from(credential.publicKey),
      counter: credential.counter,
      deviceType: info.credentialDeviceType,
      backedUp: info.credentialBackedUp,
      transports: (response.response.transports ?? []) as unknown as Record<string, unknown>[],
      nickname: null,
      aaguid: info.aaguid,
      createdAt: now,
    });
    if (vob) {
      const applied = await applyVobSignup(tx, pending.userId, vob, now);
      account.registrationOrigin = "discord_vob";
      venuePlaceId = applied.organizationId;
      vobPending = applied.pending;
    }
    if (venue) {
      const applied = await applyVenueSignup(tx, pending.userId, venue, now);
      account.registrationOrigin = applied.origin;
      venuePlaceId = applied.placeId;
    }
    if (withinTx) await withinTx(tx, account);
  });

  logUserRegister(pending.userId, "(passkey-only)", "passkey", { ip: ctx.ip });
  if (vob && venuePlaceId && vobPending) {
    // サーバー参加から日が浅い: 組織には入れず許可待ち。確定後に管理者チャンネルへ知らせる (待たない)。
    logAuthEvent({ event: "user.vob_registration.pending", userId: pending.userId, placeId: venuePlaceId });
    notifyVobPendingSignup(vob);
  } else if (vob && venuePlaceId) logAuthEvent({ event: "user.vob_registration.joined", userId: pending.userId, placeId: venuePlaceId });
  else if (venuePlaceId) logAuthEvent({ event: "user.venue_registration.joined", userId: pending.userId, placeId: venuePlaceId });
  return account;
}

/**
 * 引き継ぎ要求の完了権を取る (承認済み・1 回限り)。新しい端末のアカウントはまだ無いので joiner は null。
 * 失敗したら abort して、別の試行 (WebAuthn の取消後の再試行) で使えるようにする。
 */
async function beginFederatedSignup(p: Record<string, unknown>) {
  const parsed = signupFinishSchema.safeParse(p);
  const federation = parsed.success ? parsed.data.federation : undefined;
  if (!federation) return null;
  const { joinRequestStore } = await import("../federation/join-request-instance.js");
  const record = await joinRequestStore.beginCompletion(federation.requestId, federation.deviceSecret, null);
  if (record.kind !== "new_device") {
    await joinRequestStore.abortCompletion(federation.requestId);
    throw AppError.badRequest("This sign-in transfer adds an existing account; finish it from that account");
  }
  return { store: joinRequestStore, record };
}

/** REST: 作成したアカウントの JWT ペアを返す (Cernere 自身の /login や device 登録が使う)。 */
async function signupFinish(p: Record<string, unknown>, ctx: RequestCtx): Promise<RouteResult> {
  let tokens: Awaited<ReturnType<typeof generateTokenPair>> | null = null;
  const federated = await beginFederatedSignup(p);
  let federatedName: string | null = null;
  let account: SignedUpAccount;
  try {
    account = await finalizePasskeySignup(p, ctx, async (tx, created) => {
      if (federated) {
        const { joinFederation } = await import("../federation/store.js");
        const joined = await joinFederation(tx, {
          approverUserId: federated.record.approverUserId!, joinerUserId: created.userId,
          via: "qr_new_device", device: federated.record.device ?? undefined,
        });
        // 名前は聞かない (主のプロフィールを使う、§4.1-5)。この端末のアカウントにも主の名前を写しておく。
        const primary = (await tx.select({ displayName: schema.users.displayName }).from(schema.users)
          .where(eq(schema.users.id, joined.primaryUserId)).limit(1))[0];
        federatedName = primary?.displayName ?? "";
        await tx.update(schema.users).set({
          displayName: federatedName, displayNameSource: DISPLAY_NAME_SOURCE_FEDERATION, updatedAt: new Date(),
        }).where(eq(schema.users.id, created.userId));
      }
      await issueSignupSession(tx, created);
    });
  } catch (error) {
    if (federated) await federated.store.abortCompletion(federated.record.id);
    throw error;
  }
  if (federated) await federated.store.finishCompletion(federated.record);
  return signupResponse(account, tokens, federated ? federatedName : null);

  async function issueSignupSession(tx: SignupTx, created: SignedUpAccount): Promise<void> {
    const pair = await generateTokenPair(created.userId, created.role, undefined, { database: tx });
    await tx.insert(schema.refreshSessions).values({
      authEpoch: pair.authEpoch, id: crypto.randomUUID(),
      userId: created.userId,
      refreshToken: hashRefreshToken(pair.refreshToken),
      expiresAt: new Date(Date.now() + REFRESH_TOKEN_DAYS * 24 * 60 * 60 * 1000),
    });
    tokens = pair;
  }
}

function signupResponse(
  account: SignedUpAccount,
  tokens: { accessToken: string; refreshToken: string; role: string } | null,
  /** 引き継ぎで作ったときの名前 (主の名前)。通常の signup は null */
  federatedName: string | null,
): RouteResult {
  const federated = federatedName !== null;
  // withinTx は transaction 成功時に必ず走るため、 ここで null なら実装上の不整合。
  if (!tokens) throw new Error("Passkey signup did not issue a session");
  return {
    status: "201 Created",
    data: {
      user: {
        id: account.userId,
        displayName: federatedName || null,
        email: null,
        // 引き継ぎで連携に入ったアカウントは主の role (account-federation §3.1)。
        role: tokens.role,
        // 引き継ぎで作ったアカウントは主の名前を使うので名前入力へ送らない (§4.1-5)。
        needsProfile: !federated,
        federated,
        registrationOrigin: account.registrationOrigin,
      },
      accessToken: tokens.accessToken,
      refreshToken: tokens.refreshToken,
    },
  };
}

/**
 * composite (埋め込み SDK / popup) 用 passkey signup finish: JWT は返さず authCode を発行する。
 * 呼び出し元サービスは自分の backend 経由で /api/auth/exchange して service_token を得る。
 */
async function compositeSignupFinish(p: Record<string, unknown>, ctx: RequestCtx): Promise<RouteResult> {
  const binding = await resolveAuthCodeBinding(p, ctx);
  // 引き継ぎ (連携) は Cernere 自身の画面 (/federate) からだけ行う。
  if (p.federation !== undefined) throw AppError.badRequest("Finish the sign-in transfer in Cernere");
  const registration = { ...p };
  for (const key of ["target", "targetMode", "client_id", "code_challenge", "state", "code_audience"]) delete registration[key];
  const account = await finalizePasskeySignup(registration, ctx);
  try {
    await ensureProjectRowForComposite(account.userId, ctx);
    const authCode = await issueAuthCode({
      binding,
      userId: account.userId,
      displayName: "",
      email: null,
      role: account.role,
      service: compositeConsentRequest(p, ctx),
    });
    return { status: "201 Created", data: { authCode } };
  } catch (error) {
    if (error instanceof ConsentRequiredError) return { status: "403 Forbidden", data: consentRequiredBody(error) };
    // WebAuthn 検証と user/passkey 作成は既に commit 済み。一般的な「登録失敗」に
    // すると同じ signupId を再送しても回復できないため、作成済みであることと
    // 新しい passkey で login できる復旧手順を明示する。内部障害の詳細は返さない。
    throw new Error(
      "Account creation completed, but sign-in completion failed. Return to login and use your new passkey.",
    );
  }
}

async function registerBegin(authHeader: string, actionProof: string): Promise<RouteResult> {
  const { id: userId, token } = await requireUserId(authHeader);
  const user = (await db.select().from(schema.users).where(eq(schema.users.id, userId)).limit(1))[0];
  if (!user) throw new Error("Unauthorized: user not found");

  // 既存クレデンシャル (= 同じ認証器を 2 重登録させない)
  const existing = await db.select({
    credentialId: schema.passkeys.credentialId,
    transports: schema.passkeys.transports,
  }).from(schema.passkeys).where(activePasskeysOf(userId));

  // 最初の passkey は step-up 自体に使える資格情報がまだ無いためブートストラップとして許可する。
  // 2 本目以降は、既存 passkey による fresh authentication を必須にする。
  if (existing.length > 0) {
    await actionProofStore.consume(actionProof, {
      userId,
      binding: httpActionBinding(token),
      action: "passkey.register",
      resource: userId,
    });
  }

  const opts = await generateRegistrationOptions({
    rpName: RP_NAME,
    rpID: RP_ID,
    userName: user.email ?? user.login,
    userDisplayName: user.displayName,
    userID: new TextEncoder().encode(userId),
    attestationType: "none",
    excludeCredentials: existing.map((e) => ({
      id: e.credentialId,
      transports: Array.isArray(e.transports)
        ? (e.transports as AuthenticatorTransportFuture[])
        : undefined,
    })),
    authenticatorSelection: REGISTRATION_AUTHENTICATOR_SELECTION,
  });

  await redis.set(challengeKey("reg", userId), opts.challenge, "EX", CHALLENGE_TTL_SEC);
  return { status: "200 OK", data: opts };
}

async function registerFinish(authHeader: string, p: Record<string, unknown>): Promise<RouteResult> {
  const { id: userId } = await requireUserId(authHeader);
  const response = p.response as RegistrationResponseJSON | undefined;
  const nickname = typeof p.nickname === "string" ? p.nickname.trim().slice(0, 64) : null;
  if (!response) throw new Error("response is required");

  const expectedChallenge = await redis.get(challengeKey("reg", userId));
  if (!expectedChallenge) throw new Error("Challenge expired or missing — please retry");

  const verification = await verifyRegistrationResponse({
    response,
    expectedChallenge,
    expectedOrigin: CERNERE_ORIGINS,
    expectedRPID: RP_ID,
    // 登録 options で userVerification:'required' を指示しているので、 finish でも
    // UV フラグを必須化して「UV 無しで作られた passkey」 を弾く。 こうすると Ostiarius
    // の required 検証で確実に通る credential だけが登録される。 既存 passkey の
    // ログイン (login-finish) には影響しない (新規登録のみ)。
    requireUserVerification: true,
  });
  if (!verification.verified || !verification.registrationInfo) {
    throw new Error("Passkey registration failed verification");
  }

  const info = verification.registrationInfo;
  const credential = info.credential;
  await db.transaction(async (tx) => {
    await tx.insert(schema.passkeys).values({
      id: crypto.randomUUID(),
      userId,
      credentialId: credential.id,
      publicKey: Buffer.from(credential.publicKey),
      counter: credential.counter,
      deviceType: info.credentialDeviceType,           // 'singleDevice' | 'multiDevice'
      backedUp: info.credentialBackedUp,
      transports: (response.response.transports ?? []) as unknown as Record<string, unknown>[],
      nickname,
      aaguid: info.aaguid,
      createdAt: new Date(),
    });
    await recordSecurityEvent(tx, userId, "passkey.added", { device: nickname ?? undefined });
  });
  await redis.del(challengeKey("reg", userId));
  devLog("passkey.register.ok", { userId, credentialId: credential.id });
  return {
    status: "201 Created",
    data: { ok: true, credentialId: credential.id, nickname, deviceType: info.credentialDeviceType, backedUp: info.credentialBackedUp },
  };
}

// ─── LOGIN ────────────────────────────────────────────────────────

const loginChallenges = new PasskeyLoginChallengeStore(redis, CHALLENGE_TTL_SEC);

function selfLoginIntent(): PasskeyLoginIntent {
  return { binding: null, expectedOrigins: assertionOrigins("cernere"), embeddingOrigins: null, request: null };
}

async function compositeLoginIntent(p: Record<string, unknown>, ctx: RequestCtx, binding?: AuthCodeBinding): Promise<PasskeyLoginIntent> {
  const destination = binding ?? await resolveAuthCodeBinding(p, ctx);
  const target = typeof p.target === "string" ? p.target : "";
  const expectedOrigins = destination.audience === "cernere" ? assertionOrigins("cernere")
    : assertionOrigins(destination.audience, { origin: new URL(target).origin, ceremonyOrigin: ctx.origin });
  return {
    binding: destination, expectedOrigins,
    ...(p.devicePublicKey !== undefined ? { devicePublicKey: readDevicePublicKey(p.devicePublicKey) } : {}),
    embeddingOrigins: destination.audience === "cernere" ? null : [new URL(target).origin],
    request: { target, targetMode: p.targetMode === "redirect" ? "redirect" : "post_message",
      state: typeof p.state === "string" ? p.state : "", codeChallenge: String(p.code_challenge) },
  };
}

async function compositeLoginBegin(p: Record<string, unknown>, ctx: RequestCtx): Promise<RouteResult> {
  const intent = await compositeLoginIntent(p, ctx);
  if (intent.devicePublicKey && intent.binding) trustedDeviceContext(ctx, intent.binding);
  return loginBegin(p, ctx, intent);
}

async function loginBegin(p: Record<string, unknown>, ctx: RequestCtx, intent: PasskeyLoginIntent = selfLoginIntent()): Promise<RouteResult> {
  if (intent.binding === null && ["client_id", "target", "code_challenge", "code_audience"].some(key => p[key] !== undefined)) {
    throw AppError.badRequest("Use composite-login-begin for a Composite ceremony");
  }
  // email が来れば「そのユーザ専用」 のクレデンシャルだけを allow に詰める。
  // 来なければ "usernameless" (= 認証器が自分の登録済 credential を提示) を許す。
  const email = typeof p.email === "string" ? p.email.trim() : "";
  // project WS では email もサービスが自由に変えられるため、常に authenticated
  // projectKey を使う。REST は接続元 IP と「email × 接続元」で数え、email 単独では数えない
  // (他人のアドレスを送り続けて本人を締め出せないように)。
  for (const rule of passkeyLoginRateLimits(email, ctx)) await checkRateLimit(rule.key, rule.max, rule.windowSecs);

  let allowCredentials: { id: string; transports?: AuthenticatorTransportFuture[] }[] | undefined;
  // 応答に userId を載せない (email から内部 ID を引けてしまう)。検証は credential 側で利用者を引く。
  const challengeOwner = "anon:" + crypto.randomUUID();

  if (email) {
    const user = (await db.select({ id: schema.users.id })
      .from(schema.users).where(eq(schema.users.email, email)).limit(1))[0];
    const rows = user
      ? await db.select({
        credentialId: schema.passkeys.credentialId,
        transports: schema.passkeys.transports,
      }).from(schema.passkeys).where(activePasskeysOf(user.id))
      : [];
    // 未登録・passkey 無しでも同じ形で返し、登録の有無を外から分からなくする。
    // transports は付けない。本物だけに付くと、偽物との形の違いで登録の有無が分かる
    // (transports は認証器を探す順番のヒントで、無くてもブラウザは全経路を試す)。
    allowCredentials = rows.length > 0
      ? rows.map((r) => ({ id: r.credentialId }))
      : passkeyLoginDecoy(email, config.jwtSecret);
  }

  const opts = await generateAuthenticationOptions({
    rpID: RP_ID,
    allowCredentials,
    // Windows Hello では生体認証または端末 PIN、対応端末では生体認証を必須にする。
    userVerification: "required",
  });

  await loginChallenges.issue(challengeOwner, opts.challenge, intent);
  return { status: "200 OK", data: { options: opts, challengeOwner } };
}

/** WebAuthn assertion を verify して、 紐付くユーザを返す。 verify 成功時は
 *  counter を進めて last_used_at + last_login_at を更新する。 通常 login と
 *  composite login の両方から使う共通部。 */
async function verifyPasskeyAssertion(
  p: Record<string, unknown>,
  ctx: RequestCtx,
  intent: PasskeyLoginIntent = selfLoginIntent(),
): Promise<{
  user: typeof schema.users.$inferSelect;
  challengeOwner: string;
  /** 認証に使われた passkey 行。 発行する Device Credential の root として記録する。 */
  passkeyId: string;
  verifiedAt: number;
}> {
  const response = p.response as AuthenticationResponseJSON | undefined;
  const challengeOwner = typeof p.challengeOwner === "string" ? p.challengeOwner : "";
  if (!response) throw new Error("response is required");
  if (!challengeOwner) throw new Error("challengeOwner is required");

  const expectedChallenge = await loginChallenges.consume(challengeOwner, intent);

  // 提示された credential.id (= base64url) で passkey を DB から引く
  // 論理失効済み passkey では認証させない (§7.1)。 hard delete をやめた分、
  // ここで弾かないと失効済みの資格情報でログインできてしまう。
  const cred = (await db.select().from(schema.passkeys)
    .where(and(
      eq(schema.passkeys.credentialId, response.id),
      isNull(schema.passkeys.revokedAt),
    )).limit(1))[0];
  if (!cred) {
    logUserLoginFailed(undefined, "passkey", "credential not registered", ctx);
    throw new Error("Unauthorized: passkey not registered");
  }

  const verification = await verifyAuthenticationResponse({
    response,
    expectedChallenge,
    expectedOrigin: intent.expectedOrigins,
    expectedRPID: RP_ID,
    credential: {
      id: cred.credentialId,
      publicKey: new Uint8Array(cred.publicKey),
      counter: Number(cred.counter),
      transports: Array.isArray(cred.transports)
        ? (cred.transports as AuthenticatorTransportFuture[])
        : undefined,
    },
    requireUserVerification: true,
  }, intent.embeddingOrigins ?? undefined);
  if (!verification.verified) {
    logUserLoginFailed(undefined, "passkey", "signature failed", ctx);
    throw new Error("Unauthorized: passkey signature failed");
  }

  const verifiedAt = Date.now();
  const newCounter = verification.authenticationInfo.newCounter;
  const user = await db.transaction(async tx => {
    // Serialize with passkey deletion and recovery, then re-check the verified credential.
    const current = (await tx.select().from(schema.users).where(eq(schema.users.id, cred.userId)).for("update"))[0];
    const active = (await tx.select().from(schema.passkeys)
      .where(and(eq(schema.passkeys.id, cred.id), isNull(schema.passkeys.revokedAt))).limit(1))[0];
    if (!current || !active || active.userId !== current.id || Number(active.counter) !== Number(cred.counter)) {
      throw AppError.unauthorized("Passkey authorization changed; authenticate again");
    }
    await tx.update(schema.passkeys).set({ counter: newCounter, lastUsedAt: new Date() }).where(eq(schema.passkeys.id, active.id));
    await tx.update(schema.users).set({ lastLoginAt: new Date(), updatedAt: new Date() }).where(eq(schema.users.id, current.id));
    // 新しいセッションの確立を本人へ知らせる (SPEC-LOGIN-ALERT)。REST・composite・端末セッションの全経路がここを通る。
    await recordSecurityEvent(tx, current.id, "session.new", { device: summarizeUserAgent(ctx.userAgent) });
    return current;
  });
  return { user, challengeOwner, passkeyId: cred.id, verifiedAt };
}

async function loginFinish(p: Record<string, unknown>, ctx: RequestCtx): Promise<RouteResult> {
  const { user, passkeyId, verifiedAt } = await verifyPasskeyAssertion(p, ctx);
  const authentication = completedAuthentication("passkey", user.mfaRevision, verifiedAt);
  if (config.deviceSessionsEnabled && p.deviceSession === true) {
    if (!ctx.hostname) throw AppError.forbidden("Browser device context required");
    assertDeviceOrigin(ctx.origin ?? "");
    const issued = await issueDeviceCredential({ userId: user.id, rootPasskeyId: passkeyId, clientKind: "browser", authentication, authEpoch: user.authEpoch });
    const accessToken = await generateAccessToken(user.id, user.role, authentication, { deviceId: issued.deviceId, authEpoch: user.authEpoch });
    const role = await resolveEffectiveRole(user.id, user.role);
    return { status: "200 OK", cookies: [buildDeviceCookie(issued.token, ctx.hostname, issued.expiresAt)], data: {
      user: { id: user.id, login: user.login, displayName: user.displayName, email: user.email, role, avatarUrl: user.avatarUrl },
      accessToken, refreshToken: "", deviceSession: true,
    } };
  }
  const { accessToken, refreshToken, authEpoch, role } = await generateTokenPair(user.id, user.role, authentication, { authEpoch: user.authEpoch });
  const expiresAt = new Date(Date.now() + REFRESH_TOKEN_DAYS * 24 * 60 * 60 * 1000);
  await db.insert(schema.refreshSessions).values({
    authEpoch, id: crypto.randomUUID(), userId: user.id, refreshToken: hashRefreshToken(refreshToken), expiresAt, authentication,
  });
  logUserLogin(user.id, user.email ?? user.login, "passkey", { ip: ctx.ip });

  return {
    status: "200 OK",
    data: {
      user: {
        id: user.id,
        login: user.login,
        displayName: user.displayName,
        email: user.email,
        role,
        avatarUrl: user.avatarUrl,
      },
      accessToken,
      refreshToken,
    },
  };
}

/** composite popup 用 passkey finish: JWT は返さず、 authCode を発行する。
 *  親サービス (Memoria Hub 等) が postMessage で受け取り、 /api/auth/exchange
 *  経由で実トークンに交換する。 */
async function compositeLoginFinish(p: Record<string, unknown>, ctx: RequestCtx): Promise<RouteResult> {
  const binding = await resolveAuthCodeBinding(p, ctx);
  const intent = await compositeLoginIntent(p, ctx, binding);
  const registration = intent.devicePublicKey
    ? { ...trustedDeviceContext(ctx, binding), publicKey: intent.devicePublicKey } : null;
  const { user, verifiedAt, passkeyId } = await verifyPasskeyAssertion(p, ctx, intent);
  // 送り先 (popup / redirect の target) があるか、サービス経由 (project WS) なら、authCode はサービスへ渡る。
  // 送り先の無い REST は Cernere 自身の /login (許可待ちでも入れる。交換は Cernere の画面からだけ)。
  const audience = binding.audience;
  if (audience === "service") await requireServiceAccess(user.id);
  let authCode: string;
  try {
    authCode = await issueAuthCode({
      audience,
      binding,
      userId: user.id,
      displayName: user.displayName,
      email: user.email,
      role: user.role ?? "general",
      authentication: completedAuthentication("passkey", user.mfaRevision, verifiedAt),
      authEpoch: user.authEpoch,
      ...(audience === "service" ? { service: compositeConsentRequest(p, ctx) } : {}),
    });
  } catch (error) {
    // 同意が要る: authCode は出さず consent_required + consentUrl を返す。popup はそのまま /consent を開き、
    // サービス経由 (project WS) はサービスが consentUrl を popup で開く (spec/interface/auth-flows.md)。
    if (error instanceof ConsentRequiredError) {
      logUserLogin(user.id, user.email ?? user.login, "passkey-composite-consent-required", { ip: ctx.ip });
      return { status: "403 Forbidden", data: consentRequiredBody(error) };
    }
    throw error;
  }
  await ensureProjectRowForComposite(user.id, ctx);
  const device = registration ? await issueDeviceCredential({
    userId: user.id, rootPasskeyId: passkeyId, clientKind: "browser", authEpoch: user.authEpoch,
    authentication: completedAuthentication("passkey", user.mfaRevision, verifiedAt), proof: registration,
  }) : null;
  logUserLogin(user.id, user.email ?? user.login, "passkey-composite", { ip: ctx.ip });
  return { status: "200 OK", data: { authCode, ...(device ? { deviceId: device.deviceId } : {}) } };
}

/**
 * composite の authCode の渡し先。project WS 経由ならその project (サービスの backend を通るので
 * channel = service)、popup / redirect なら送り先 (target) の origin から逆引きする。
 */
function compositeConsentRequest(p: Record<string, unknown>, ctx: RequestCtx): ServiceConsentRequest {
  if (ctx.projectKey) return { subject: { projectKey: ctx.projectKey }, channel: "service" };
  const target = typeof p.target === "string" ? p.target : "";
  if (!target) return { subject: null, channel: "browser", reason: "composite request without target" };
  return {
    subject: { origin: target },
    continuation: { mode: p.targetMode === "redirect" ? "redirect" : "post_message", target, state: typeof p.state === "string" ? p.state : undefined },
    channel: "browser",
  };
}

// ─── 別端末の追加 (SPEC-DEVICE-PAIRING) ─────────────────────────

const pairingIdSchema = z.object({ pairingId: z.string().uuid() }).strict();
const pairingApproveSchema = z.object({ pairingId: z.string().uuid(), matchCode: z.string().regex(/^\d{4}$/) }).strict();

async function pairingCreate(authHeader: string): Promise<RouteResult> {
  const { id: userId } = await requireUserId(authHeader);
  await checkRateLimit(`passkey-pairing-create:${userId}`, 10, 600);
  return { status: "200 OK", data: await createDevicePairing(userId) };
}

async function pairingRegisterBegin(p: Record<string, unknown>, ctx: RequestCtx): Promise<RouteResult> {
  // token は単回で総当たりの意味が無い。NAT 配下の教室でも詰まらない程度の上限にする。
  await checkRateLimit(`passkey-pairing-begin:${rateLimitSubject(ctx.ip)}`, 60, 600);
  const token = typeof p.token === "string" ? p.token : "";
  return { status: "200 OK", data: await beginPairingRegistration(token) };
}

async function pairingRegisterFinish(p: Record<string, unknown>, ctx: RequestCtx): Promise<RouteResult> {
  const ceremonyId = typeof p.ceremonyId === "string" ? p.ceremonyId : "";
  const response = p.response as RegistrationResponseJSON | undefined;
  if (!ceremonyId || !response) throw AppError.badRequest("ceremonyId and response are required");
  const nickname = typeof p.nickname === "string" ? p.nickname.trim().slice(0, 64) || null : null;
  const result = await finishPairingRegistration({ ceremonyId, response, nickname, userAgent: ctx.userAgent });
  return { status: "202 Accepted", data: { pending: true, ...result } };
}

async function pairingStatus(authHeader: string, p: Record<string, unknown>): Promise<RouteResult> {
  const { id: userId } = await requireUserId(authHeader);
  const parsed = pairingIdSchema.safeParse(p);
  if (!parsed.success) throw AppError.badRequest("pairingId is required");
  const status = await getPairingStatus(userId, parsed.data.pairingId);
  // 承認の proof を取るため、候補があるときは束縛先 (resource) を返す。
  const approvalResource = status.state === "candidate"
    ? pairingApprovalResource(parsed.data.pairingId, await pairingCandidateId(userId, parsed.data.pairingId))
    : undefined;
  return { status: "200 OK", data: { ...status, approvalResource } };
}

async function pairingApprove(authHeader: string, p: Record<string, unknown>, actionProof: string): Promise<RouteResult> {
  const { id: userId, token } = await requireUserId(authHeader);
  const parsed = pairingApproveSchema.safeParse(p);
  if (!parsed.success) throw AppError.badRequest("pairingId and the 4-digit number shown on the other device are required");
  const claims = await verifyToken(token);
  const candidateId = await pairingCandidateId(userId, parsed.data.pairingId);
  await actionProofStore.consume(actionProof, {
    userId,
    binding: httpActionBinding(token),
    action: "passkey.pairing_approve",
    resource: pairingApprovalResource(parsed.data.pairingId, candidateId),
  });
  await approvePairing(userId, parsed.data.pairingId, candidateId, Number(claims?.authEpoch ?? 0), parsed.data.matchCode);
  return { status: "200 OK", data: { approved: true } };
}

async function pairingReject(authHeader: string, p: Record<string, unknown>): Promise<RouteResult> {
  const { id: userId } = await requireUserId(authHeader);
  const parsed = pairingIdSchema.safeParse(p);
  if (!parsed.success) throw AppError.badRequest("pairingId is required");
  await rejectPairing(userId, parsed.data.pairingId);
  return { status: "200 OK", data: { rejected: true } };
}

// ─── プロフィール画面用: 一覧 + 削除 ──────────────────────────

async function listPasskeys(authHeader: string): Promise<RouteResult> {
  const { id: userId } = await requireUserId(authHeader);
  const rows = await db.select({
    id: schema.passkeys.id,
    credentialId: schema.passkeys.credentialId,
    nickname: schema.passkeys.nickname,
    deviceType: schema.passkeys.deviceType,
    backedUp: schema.passkeys.backedUp,
    aaguid: schema.passkeys.aaguid,
    createdAt: schema.passkeys.createdAt,
    lastUsedAt: schema.passkeys.lastUsedAt,
  })
    .from(schema.passkeys)
    .where(activePasskeysOf(userId))
    .orderBy(sql`${schema.passkeys.createdAt} DESC`);
  return { status: "200 OK", data: { items: rows } };
}

async function deletePasskey(
  authHeader: string,
  p: Record<string, unknown>,
  actionProof: string,
): Promise<RouteResult> {
  const { id: userId, token } = await requireUserId(authHeader);
  const id = typeof p.id === "string" ? p.id : "";
  if (!id) throw new Error("id is required");

  await actionProofStore.consume(actionProof, {
    userId,
    binding: httpActionBinding(token),
    action: "passkey.delete",
    resource: id,
  });

  const removed = await db.transaction(async (tx) => {
    // 同一ユーザの並行削除を直列化し、2本を同時に削除して0本になる競合を防ぐ。
    await tx.select({ id: schema.users.id }).from(schema.users)
      .where(eq(schema.users.id, userId)).for("update");
    const owned = await tx.select({ id: schema.passkeys.id })
      .from(schema.passkeys).where(activePasskeysOf(userId));
    if (!owned.some((passkey) => passkey.id === id)) {
      throw AppError.notFound("Passkey not found");
    }
    if (owned.length <= 1) {
      throw AppError.conflict("The final passkey cannot be deleted");
    }
    // hard delete をやめ論理失効にする (§7.1)。 行を残すのは、 どの端末が
    // どの passkey 由来かを後から辿れないと失効連動も監査もできないため。
    const changed = await tx.update(schema.passkeys)
      .set({ revokedAt: new Date() })
      .where(and(
        eq(schema.passkeys.id, id),
        eq(schema.passkeys.userId, userId),
        isNull(schema.passkeys.revokedAt),
      ))
      .returning({ id: schema.passkeys.id });
    await tx.update(schema.deviceCredentials).set({ revokedAt: new Date(), revokedReason: "passkey_revoked" }).where(eq(schema.deviceCredentials.rootPasskeyId, id));
    if (changed.length > 0) await recordSecurityEvent(tx, userId, "passkey.removed");
    return changed;
  });

  return { status: "200 OK", data: { ok: true, removed: removed.length } };
}

// ─── EXPORT (会場ゲートウェイ用 bulk 公開鍵取得) ──────────────────
//
// Ostiarius がオフラインで WebAuthn assertion を検証するため、 登録済み
// passkey の公開鍵を一括取得する。 返すのは公開鍵 (COSE bytes を base64) と
// 検証に必要な最小フィールドのみ。 秘密情報は一切含めない。 認可は admin /
// service 限定 (requireExportAuth)。 CONTRACTS.md §2。

async function exportPasskeys(authHeader: string, query: string): Promise<RouteResult> {
  await requireExportAuth(authHeader, EXPORT_SCOPES.passkeyExport);

  // ?project=<key> は将来の絞り込み用。 passkeys テーブルに project 概念が
  // 無い (= user に紐付くのみ) ため、 現状は受け取るだけで全件を返す。
  const params = new URLSearchParams(query);
  const project = params.get("project") ?? undefined;
  const rawFacilityId = params.get("facilityId") ?? undefined;
  const parsedFacilityId = z.string().uuid().optional().safeParse(rawFacilityId);
  if (!parsedFacilityId.success) throw AppError.badRequest("facilityId must be a UUID");
  const facilityId = parsedFacilityId.data;

  const rows = await db.select({
    userId: schema.passkeys.userId,
    credentialId: schema.passkeys.credentialId,
    publicKey: schema.passkeys.publicKey,
    counter: schema.passkeys.counter,
    transports: schema.passkeys.transports,
  }).from(schema.passkeys).where(isNull(schema.passkeys.revokedAt));

  const userIds = [...new Set(rows.map((r) => r.userId))];
  const memberships = userIds.length === 0 ? [] : await db.select({
    userId: schema.organizationMembers.userId,
    facilityId: schema.organizationMembers.organizationId,
    role: schema.organizationMembers.role,
  }).from(schema.organizationMembers).where(inArray(schema.organizationMembers.userId, userIds));
  const membershipByUser = new Map<string, typeof memberships>();
  for (const membership of memberships) {
    const list = membershipByUser.get(membership.userId) ?? [];
    list.push(membership); membershipByUser.set(membership.userId, list);
  }

  const credentials = rows
    .filter((r) => !facilityId || membershipByUser.get(r.userId)?.some((m) => m.facilityId === facilityId))
    .map((r) => {
      // 施設指定時に、同じユーザーが所属する別施設の ID / role を漏らさない。
      const visibleMemberships = (membershipByUser.get(r.userId) ?? [])
        .filter((membership) => !facilityId || membership.facilityId === facilityId);
      return {
        userId: r.userId,
        credentialId: r.credentialId,                              // base64url (登録時のまま)
        publicKey: Buffer.from(r.publicKey).toString("base64"),   // COSE bytes → base64
        counter: Number(r.counter),
        transports: Array.isArray(r.transports) ? (r.transports as string[]) : [],
        roles: [...new Set(visibleMemberships.map((m) => m.role))],
        facilityIds: [...new Set(visibleMemberships.map((m) => m.facilityId))],
      };
    });

  devLog("passkey.export", { count: credentials.length, project: project ?? null, facilityId: facilityId ?? null });
  return { status: "200 OK", data: { credentials } };
}

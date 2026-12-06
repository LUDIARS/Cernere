/**
 * Drizzle ORM スキーマ定義
 *
 * 既存の PostgreSQL マイグレーション (migrations/001-008) に対応。
 */

import {
  pgTable, text, uuid, timestamp, bigint, boolean, jsonb, integer, smallint, customType,
  primaryKey, uniqueIndex, index, check,
} from "drizzle-orm/pg-core";
import { sql } from "drizzle-orm";
export * from './workload-schema.js';
export * from './mcp-schema.js';

// drizzle 標準には bytea 型がないので簡易 custom type で代用 (= raw Buffer / Uint8Array)
const bytea = customType<{ data: Buffer; default: false }>({
  dataType() { return "bytea"; },
});

// ── Users ────────────────────────────────────────────────────

export const users = pgTable("users", {
  id: uuid("id").primaryKey(),
  githubId: bigint("github_id", { mode: "number" }).unique(),
  login: text("login").notNull(),
  displayName: text("display_name").notNull(),
  avatarUrl: text("avatar_url"),
  email: text("email"),
  role: text("role").notNull().default("general"),
  passwordHash: text("password_hash"),

  // Google OAuth
  // accessToken / refreshToken は保存時暗号化 (lib/crypto/secret-box, AES-256-GCM)。
  // 書込みは必ず encryptSecret() を通すこと。読出し時は decryptSecret()。RULE.md §7.2。
  googleId: text("google_id").unique(),
  googleAccessToken: text("google_access_token"),
  googleRefreshToken: text("google_refresh_token"),
  googleTokenExpiresAt: bigint("google_token_expires_at", { mode: "number" }),
  googleScopes: jsonb("google_scopes"),

  // Discord is an identifier link only; access tokens are intentionally not retained.
  discordId: text("discord_id").unique(),
  discordUsername: text("discord_username"),

  // MFA
  // MFA secret は保存時に encryptSecret()/decryptSecret() を必ず通す。RULE.md §7.2。
  totpSecret: text("totp_secret"),
  totpEnabled: boolean("totp_enabled").notNull().default(false),
  totpLastStep: bigint("totp_last_step", { mode: "number" }),
  mfaRevision: integer("mfa_revision").notNull().default(0),
  phoneNumber: text("phone_number"),
  phoneVerified: boolean("phone_verified").notNull().default(false),
  mfaEnabled: boolean("mfa_enabled").notNull().default(false),
  mfaMethods: jsonb("mfa_methods").notNull().default([]),

  // 表示名の出所 (spec/feature/edge-assertion-login.md §5.2.2)。
  // 'provisional' = email ローカル部の暫定値 / 'idp' = IdP 由来 / 'user' = 本人設定。
  // 'user' は自動上書きしない。 既定を 'user' にしてあるのは、 既存ユーザの
  // 表示名をエッジ認証の初回ログインで書き換えないため。
  displayNameSource: text("display_name_source").notNull().default("user"),

  // WebAuthn の opaque user handle 用の列 (spec/plan/passkey-default-authentication.md §6.1)。
  // 現時点では migration 052 が既存 passkey 保有者へ backfill するだけで、 発行・検証
  // 経路はまだ users.id の UTF-8 byte 列を userID に使う。 乱数 handle へ移す際は
  // 登録・回復・login の全経路を同時に切り替えること (混在させると同一 user が
  // authenticator 上で別アカウントに見える)。
  webauthnUserId: text("webauthn_user_id"),
  // 回復・全端末失効で increment し、 旧 access token / WS session を無効化する (§7.1)。
  authEpoch: bigint("auth_epoch", { mode: "number" }).notNull().default(0),
  // リカバリー QR の世代。再発行・回復確定・運用者回復で進め、保留中の回復要求を無効にする。
  recoveryGeneration: integer("recovery_generation").notNull().default(0),
  // Google 連携時に Google が検証したアドレス。ログイン通知の宛先として本人が有効にしたときだけ使う。
  googleVerifiedEmail: text("google_verified_email"),
  // 利用許可 (案 A)。pending=許可待ち (本人用操作のみ) / active / locked。未知値は拒否側に倒す。
  accessStatus: text("access_status").notNull().default("pending"),
  accessRevision: integer("access_revision").notNull().default(0),
  accessChangedAt: timestamp("access_changed_at", { withTimezone: true }),
  // 登録の経路 (migration 080、spec/feature/venue-network-registration.md §5)。
  // 'venue' = 会場 LAN 経由 / 'outside_venue' = 会場外 (例外) / NULL = 本機能以前の登録。
  registrationOrigin: text("registration_origin"),
  registrationPlaceId: text("registration_place_id"),

  lastLoginAt: timestamp("last_login_at", { withTimezone: true }),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  uniqueIndex("idx_users_email").on(t.email),
]);

// ── Refresh Sessions ─────────────────────────────────────────

export const refreshSessions = pgTable("refresh_sessions", {
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  refreshToken: text("refresh_token").notNull().unique(),
  deviceId: uuid("device_id").references(() => deviceCredentials.id),
  authentication: jsonb("authentication"),
  authEpoch: bigint("auth_epoch", { mode: "number" }).notNull().default(0),
  expiresAt: timestamp("expires_at", { withTimezone: true }).notNull(),
  // ローテーション済み検出用。 非 null = この token は既に refresh に使われた
  // (= 再提示されたら盗用とみなす)。
  rotatedAt: timestamp("rotated_at", { withTimezone: true }),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  index("idx_refresh_sessions_user_id").on(t.userId),
  index("idx_refresh_sessions_token").on(t.refreshToken),
]);

// ── Verification Codes (MFA) ─────────────────────────────────

export const verificationCodes = pgTable("verification_codes", {
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  code: text("code").notNull(),
  method: text("method").notNull(),
  expiresAt: timestamp("expires_at", { withTimezone: true }).notNull(),
  used: boolean("used").notNull().default(false),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  index("idx_verification_codes_user_id").on(t.userId),
]);

// ── Trusted Devices (本人確認) ───────────────────────────────

export const trustedDevices = pgTable("trusted_devices", {
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  deviceHash: text("device_hash").notNull(),
  label: text("label").notNull(),
  machineInfo: jsonb("machine_info").notNull().default({}),
  browserInfo: jsonb("browser_info").notNull().default({}),
  geoInfo: jsonb("geo_info").notNull().default({}),
  lastIp: text("last_ip"),
  firstSeenAt: timestamp("first_seen_at", { withTimezone: true }).notNull().defaultNow(),
  lastSeenAt: timestamp("last_seen_at", { withTimezone: true }).notNull().defaultNow(),
  revokedAt: timestamp("revoked_at", { withTimezone: true }),
}, (t) => [
  index("idx_trusted_devices_user").on(t.userId),
  index("idx_trusted_devices_user_last_seen").on(t.userId, t.lastSeenAt),
]);

// ── Passkeys (WebAuthn / FIDO2) ──────────────────────────────
// FaceID / Touch ID / Windows Hello / Android 生体認証 / 物理キー の公開鍵を保存。
// 1 user に複数 (端末ごと / 同期パスキーで一括) 登録可能。

export const passkeys = pgTable("passkeys", {
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  credentialId: text("credential_id").notNull(),         // base64url
  publicKey: bytea("public_key").notNull(),               // COSE bytes
  counter: bigint("counter", { mode: "number" }).notNull().default(0),
  deviceType: text("device_type").notNull().default("singleDevice"),
  backedUp: boolean("backed_up").notNull().default(false),
  transports: jsonb("transports").notNull().default([]),  // ["internal"] / ["usb","nfc"] 等
  nickname: text("nickname"),                              // 表示用 (例: "iPhone 15", "Yubikey 5C")
  aaguid: text("aaguid"),
  // residentKey: "required" で成功した ceremony 由来か (§7.1)。 既存行は安全側に false。
  discoverable: boolean("discoverable").notNull().default(false),
  // 削除は hard delete ではなく論理失効 (§7.1)。 login / list / excludeCredentials /
  // counter update / export の全 query で revokedAt IS NULL を共通適用する。
  revokedAt: timestamp("revoked_at", { withTimezone: true }),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  lastUsedAt: timestamp("last_used_at", { withTimezone: true }),
}, (t) => [
  uniqueIndex("idx_passkeys_credential_id").on(t.credentialId),
  index("idx_passkeys_user").on(t.userId, t.createdAt),
]);

// ── Device Credentials / Registration Grants ─────────────────
//
// spec/plan/passkey-default-authentication.md §7.2 / §7.3。

// ── パスキーのみ認証 (spec/plan/2026-10-14-passkey-only-authentication.md) ──

/** 承認待ちのパスキー。passkeys へ移すまでログイン・action proof に使えない。 */
export const passkeyCandidates = pgTable("passkey_candidates", {
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  purpose: text("purpose").notNull(), // 'pairing' | 'recovery'
  credentialId: text("credential_id").notNull(),
  publicKey: bytea("public_key").notNull(),
  counter: bigint("counter", { mode: "number" }).notNull().default(0),
  deviceType: text("device_type").notNull().default("singleDevice"),
  backedUp: boolean("backed_up").notNull().default(false),
  transports: jsonb("transports").notNull().default([]),
  aaguid: text("aaguid"),
  nickname: text("nickname"),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  promotedAt: timestamp("promoted_at", { withTimezone: true }),
  revokedAt: timestamp("revoked_at", { withTimezone: true }),
}, (t) => [uniqueIndex("uq_passkey_candidates_credential").on(t.credentialId)]);

/** 別端末の追加。QR token は digest のみ。元端末の承認で候補を有効化する。 */
export const devicePairings = pgTable("device_pairings", {
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  tokenDigest: text("token_digest").notNull(),
  authEpoch: bigint("auth_epoch", { mode: "number" }).notNull(),
  expiresAt: timestamp("expires_at", { withTimezone: true }).notNull(),
  claimedAt: timestamp("claimed_at", { withTimezone: true }),
  candidateId: uuid("candidate_id").references(() => passkeyCandidates.id, { onDelete: "set null" }),
  matchCode: text("match_code"),
  matchAttempts: integer("match_attempts").notNull().default(0),
  candidateLabel: text("candidate_label"),
  approvedAt: timestamp("approved_at", { withTimezone: true }),
  rejectedAt: timestamp("rejected_at", { withTimezone: true }),
  revokedAt: timestamp("revoked_at", { withTimezone: true }),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [uniqueIndex("uq_device_pairings_token").on(t.tokenDigest)]);

/** リカバリー QR。秘密値は保存せず HMAC digest のみ。 */
export const userRecoveryCodes = pgTable("user_recovery_codes", {
  id: text("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  secretDigest: text("secret_digest").notNull(),
  keyId: text("key_id").notNull(),
  generation: integer("generation").notNull(),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  revokedAt: timestamp("revoked_at", { withTimezone: true }),
  usedAt: timestamp("used_at", { withTimezone: true }),
});

/** リカバリー QR による回復の待機。eligibleAt 以降に新しいキーで確定する。 */
export const recoveryRequests = pgTable("recovery_requests", {
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  recoveryCodeId: text("recovery_code_id").notNull().references(() => userRecoveryCodes.id),
  candidateId: uuid("candidate_id").notNull().references(() => passkeyCandidates.id),
  authEpoch: bigint("auth_epoch", { mode: "number" }).notNull(),
  recoveryGeneration: integer("recovery_generation").notNull(),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  eligibleAt: timestamp("eligible_at", { withTimezone: true }).notNull(),
  cancelledAt: timestamp("cancelled_at", { withTimezone: true }),
  frozenAt: timestamp("frozen_at", { withTimezone: true }),
  completedAt: timestamp("completed_at", { withTimezone: true }),
});

/** ログイン通知の出来事 (SPEC-LOGIN-ALERT)。detail に秘密値・完全な IP を入れない。 */
export const securityEvents = pgTable("security_events", {
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  kind: text("kind").notNull(),
  severity: text("severity").notNull(),
  detail: jsonb("detail").notNull().default({}),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
});

/** 通知の配送待ち。出来事と同じトランザクションで積み、worker が配送する。 */
export const notificationOutbox = pgTable("notification_outbox", {
  id: uuid("id").primaryKey(),
  eventId: uuid("event_id").notNull().references(() => securityEvents.id, { onDelete: "cascade" }),
  channel: text("channel").notNull(),
  targetRef: text("target_ref").notNull(),
  attempts: integer("attempts").notNull().default(0),
  nextAttemptAt: timestamp("next_attempt_at", { withTimezone: true }).notNull().defaultNow(),
  leasedUntil: timestamp("leased_until", { withTimezone: true }),
  deliveredAt: timestamp("delivered_at", { withTimezone: true }),
  failedAt: timestamp("failed_at", { withTimezone: true }),
  lastError: text("last_error"),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
});

/** 通知先。verifiedAt のあるものだけに配送する。 */
export const loginAlertTargets = pgTable("login_alert_targets", {
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  channel: text("channel").notNull(),
  address: text("address").notNull(),
  verificationDigest: text("verification_digest"),
  verificationExpiresAt: timestamp("verification_expires_at", { withTimezone: true }),
  verificationAttempts: integer("verification_attempts").notNull().default(0),
  verifiedAt: timestamp("verified_at", { withTimezone: true }),
  degradedAt: timestamp("degraded_at", { withTimezone: true }),
  removedAt: timestamp("removed_at", { withTimezone: true }),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
});

/** 利用申請。ユーザーごとに未決 (open) は 1 件。 */
export const registrationRequests = pgTable("registration_requests", {
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  state: text("state").notNull(),
  purpose: text("purpose").notNull(),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  decidedAt: timestamp("decided_at", { withTimezone: true }),
});

/** 許可・拒否・ロック・解除の監査。 */
export const accessDecisions = pgTable("access_decisions", {
  id: uuid("id").primaryKey(),
  actorUserId: uuid("actor_user_id").references(() => users.id, { onDelete: "set null" }),
  targetUserId: uuid("target_user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  expectedRevision: integer("expected_revision").notNull(),
  beforeStatus: text("before_status").notNull(),
  afterStatus: text("after_status").notNull(),
  reasonCode: text("reason_code").notNull(),
  requestId: uuid("request_id").references(() => registrationRequests.id, { onDelete: "set null" }),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
});

export const deviceCredentials = pgTable("device_credentials", {
  proofPublicKey: text("proof_public_key"),
  proofProject: text("proof_project"),
  proofIpTag: text("proof_ip_tag"),
  /** この id が stable な device_id になる。 */
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  /** 発行元パスキー。 監査と失効連動のための参照で、 逆向きに passkey を消さない。 */
  rootPasskeyId: uuid("root_passkey_id").references(() => passkeys.id, { onDelete: "set null" }),
  /** 'browser' | 'native' のみ。 OS / UA / 自由入力ラベルは保存しない (§6.2)。 */
  clientKind: text("client_kind").notNull(),
  /** 検証に使った master key の識別子 (CERNERE_AUTH_SESSION_KEY_ID)。 */
  tokenKeyId: text("token_key_id").notNull(),
  authentication: jsonb("authentication"),
  authEpoch: bigint("auth_epoch", { mode: "number" }),
  generation: bigint("generation", { mode: "number" }).notNull().default(0),
  currentSecretHash: text("current_secret_hash").notNull(),
  previousSecretHash: text("previous_secret_hash"),
  previousValidUntil: timestamp("previous_valid_until", { withTimezone: true }),
  lastRotationId: uuid("last_rotation_id"),
  lastRotatedAt: timestamp("last_rotated_at", { withTimezone: true }),
  expiresAt: timestamp("expires_at", { withTimezone: true }).notNull(),
  lastUsedAt: timestamp("last_used_at", { withTimezone: true }).notNull().defaultNow(),
  revokedAt: timestamp("revoked_at", { withTimezone: true }),
  revokedReason: text("revoked_reason"),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  index("idx_device_credentials_user_active").on(t.userId, t.lastUsedAt),
]);

export const registrationGrants = pgTable("registration_grants", {
  id: uuid("id").primaryKey(),
  targetAuthEpoch: bigint("target_auth_epoch", { mode: "number" }),
  issuerAuthEpoch: bigint("issuer_auth_epoch", { mode: "number" }),
  issuerMfaRevision: integer("issuer_mfa_revision"),
  /** 'bootstrap' | 'create_user' | 'recover_user' | 'email_enroll'。 */
  purpose: text("purpose").notNull(),
  /** recover_user / email_enroll のとき既存 user を指す。 */
  subjectUserId: uuid("subject_user_id").references(() => users.id, { onDelete: "cascade" }),
  /** bootstrap / create_user のとき予約する未作成 user の id。 まだ存在しないので FK にしない。 */
  pendingUserId: uuid("pending_user_id"),
  pendingWebauthnUserId: text("pending_webauthn_user_id"),
  role: text("role"),
  /** 回復時に失効させる passkey id 群。 発行時点で固定し client から変更させない (§12.2)。 */
  revokePasskeyIds: jsonb("revoke_passkey_ids").notNull().default([]),
  revokeAllExistingPasskeys: boolean("revoke_all_existing_passkeys").notNull().default(false),
  /** token 本体は保存しない。 SHA-256 digest のみ。 */
  tokenHash: text("token_hash").notNull().unique(),
  expiresAt: timestamp("expires_at", { withTimezone: true }).notNull(),
  usedAt: timestamp("used_at", { withTimezone: true }),
  revokedAt: timestamp("revoked_at", { withTimezone: true }),
  createdByUserId: uuid("created_by_user_id").references(() => users.id, { onDelete: "set null" }),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  index("idx_registration_grants_subject").on(t.subjectUserId),
]);

// ── Organizations ────────────────────────────────────────────

export const organizations = pgTable("organizations", {
  id: uuid("id").primaryKey(),
  name: text("name").notNull(),
  slug: text("slug").notNull().unique(),
  description: text("description").notNull().default(""),
  createdBy: uuid("created_by").notNull().references(() => users.id),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
});

export const faceConsents = pgTable("face_consents", {
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  policyVersion: text("policy_version").notNull(),
  facilityId: uuid("facility_id").notNull().references(() => organizations.id, { onDelete: "cascade" }),
  at: timestamp("at", { withTimezone: true }).notNull().defaultNow(),
  revokedAt: timestamp("revoked_at", { withTimezone: true }),
}, (t) => [
  index("idx_face_consents_user_facility").on(t.userId, t.facilityId),
]);

// ── Face revocations (失効指示) ────────────────────
// 顔テンプレート・顔写真の正本は Ostiarius (施設 kiosk ホスト) にあり、Cernere は
// 「この人の登録を消せ」という指示だけを持つ (spec/feature/face-consent-and-revocation.md)。
// 生体情報を一切含めない。30 日で回収する。
//
// user_id / facility_id に FK を張らないのは意図的。アカウント削除・施設削除は
// それ自身が失効指示の発生源なので、cascade で指示が消えると Ostiarius 側に
// 生体情報が残る (face_template_tombstones と同じ設計)。
export const faceRevocations = pgTable("face_revocations", {
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull(),
  facilityId: uuid("facility_id").notNull(),
  reason: text("reason").notNull(),
  at: timestamp("at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  index("idx_face_revocations_facility_time").on(t.facilityId, t.at),
]);

// ── Onsite MFA kiosks (migration 057) ───────────────────────
//
// 現地確認 MFA の attestation を署名する kiosk (Ostiarius) の Ed25519 公開鍵。
// lan_id が一意キー。失効は status='revoked' で表し、行は削除しない。
export const onsiteKiosks = pgTable("onsite_kiosks", {
  lanId: text("lan_id").primaryKey(),
  placeId: text("place_id").notNull(),
  publicKeyPem: text("public_key_pem").notNull(),
  lanUrl: text("lan_url").notNull(),
  label: text("label"),
  status: text("status").notNull().default("active"),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
  revokedAt: timestamp("revoked_at", { withTimezone: true }),
}, (t) => [
  index("idx_onsite_kiosks_status_place").on(t.status, t.placeId),
  check("onsite_kiosks_status_check", sql`${t.status} IN ('active', 'revoked')`),
]);

// ── Venue registration challenges (migration 080) ───────────
//
// 会場ネットワーク限定の新規登録の challenge。nonce は SHA-256 で保存する。
// verified_at は kiosk attestation の受理、consumed_at は signup での一回消費。
export const venueRegistrationChallenges = pgTable("venue_registration_challenges", {
  id: uuid("id").primaryKey(),
  nonceHash: text("nonce_hash").notNull().unique(),
  expiresAt: timestamp("expires_at", { withTimezone: true }).notNull(),
  verifiedAt: timestamp("verified_at", { withTimezone: true }),
  lanId: text("lan_id"),
  placeId: text("place_id"),
  consumedAt: timestamp("consumed_at", { withTimezone: true }),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  index("idx_venue_registration_challenges_expires").on(t.expiresAt),
]);

/** Cernere の Discord Bot の設定 (migration 083、1 行だけ)。Bot トークンは secret-box で暗号化 */
export const discordBotSettings = pgTable("discord_bot_settings", {
  id: smallint("id").primaryKey().default(1),
  enabled: boolean("enabled").notNull().default(false),
  applicationId: text("application_id"),
  publicKeyHex: text("public_key_hex"),
  botTokenEnc: text("bot_token_enc"),
  guildId: text("guild_id"),
  organizationId: uuid("organization_id"),
  adminChannelId: text("admin_channel_id"),
  approvalWindowDays: integer("approval_window_days").notNull().default(7),
  updatedByUserId: uuid("updated_by_user_id"),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
});

/** V.O.B の Discord 発行登録トークン (migration 081、SPEC-VOB-DISCORD-REGISTRATION)。 */
export const vobRegistrationTokens = pgTable("vob_registration_tokens", {
  id: uuid("id").primaryKey(),
  tokenHash: text("token_hash").notNull().unique(),
  discordUserId: text("discord_user_id").notNull(),
  discordUsername: text("discord_username"),
  guildJoinedAt: timestamp("guild_joined_at", { withTimezone: true }),
  organizationId: uuid("organization_id").notNull(),
  expiresAt: timestamp("expires_at", { withTimezone: true }).notNull(),
  consumedAt: timestamp("consumed_at", { withTimezone: true }),
  consumedByUserId: uuid("consumed_by_user_id"),
  revokedAt: timestamp("revoked_at", { withTimezone: true }),
  /** 発行時にサーバー参加から日が浅かった (migration 083)。登録しても管理者の許可まで pending */
  requiresApproval: boolean("requires_approval").notNull().default(false),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  index("idx_vob_registration_tokens_expires").on(t.expiresAt),
  index("idx_vob_registration_tokens_discord").on(t.discordUserId),
  index("idx_vob_registration_tokens_consumer").on(t.consumedByUserId),
]);

/** GLab の在籍区分と GitHub 反映 (migration 082、SPEC-GLAB-MEMBERSHIP-GITHUB)。 */
export const glabMemberships = pgTable("glab_memberships", {
  organizationId: uuid("organization_id").notNull(),
  userId: uuid("user_id").notNull(),
  status: text("status").notNull(),
  joinedAt: timestamp("joined_at", { withTimezone: true }).notNull(),
  alumniAt: timestamp("alumni_at", { withTimezone: true }),
  githubSyncedAt: timestamp("github_synced_at", { withTimezone: true }),
  githubSyncError: text("github_sync_error"),
  updatedBy: uuid("updated_by"),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  primaryKey({ columns: [t.organizationId, t.userId] }),
  index("idx_glab_memberships_user").on(t.userId),
]);

/** webhook で受けた GLab のリポジトリと自動付与の記録 (migration 082)。 */
export const glabGithubRepos = pgTable("glab_github_repos", {
  repoFullName: text("repo_full_name").primaryKey(),
  creatorGithubId: bigint("creator_github_id", { mode: "number" }),
  creatorUserId: uuid("creator_user_id"),
  creatorStatus: text("creator_status"),
  grantedAt: timestamp("granted_at", { withTimezone: true }),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
});

export const organizationMembers = pgTable("organization_members", {
  organizationId: uuid("organization_id").notNull().references(() => organizations.id, { onDelete: "cascade" }),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  role: text("role").notNull().default("member"),
  joinedAt: timestamp("joined_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  primaryKey({ columns: [t.organizationId, t.userId] }),
  index("idx_org_members_user").on(t.userId),
]);

// ── Project Definitions ──────────────────────────────────────

export const projectDefinitions = pgTable("project_definitions", {
  id: uuid("id").primaryKey(),
  code: text("code").notNull().unique(),
  name: text("name").notNull(),
  dataSchema: jsonb("data_schema").notNull().default({}),
  commands: jsonb("commands").notNull().default([]),
  pluginRepository: text("plugin_repository").notNull().default(""),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
});

export const organizationProjects = pgTable("organization_projects", {
  organizationId: uuid("organization_id").notNull().references(() => organizations.id, { onDelete: "cascade" }),
  projectDefinitionId: uuid("project_definition_id").notNull().references(() => projectDefinitions.id, { onDelete: "cascade" }),
  enabledAt: timestamp("enabled_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  primaryKey({ columns: [t.organizationId, t.projectDefinitionId] }),
]);

// ── Operation Logs ───────────────────────────────────────────

export const operationLogs = pgTable("operation_logs", {
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id),
  sessionId: text("session_id").notNull(),
  method: text("method").notNull(),
  params: jsonb("params").notNull().default({}),
  status: text("status").notNull(),
  error: text("error"),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  index("idx_operation_logs_user").on(t.userId),
  index("idx_operation_logs_session").on(t.sessionId),
  index("idx_operation_logs_method").on(t.method),
  index("idx_operation_logs_created").on(t.createdAt),
]);

// ── Tool Clients ─────────────────────────────────────────────

export const toolClients = pgTable("tool_clients", {
  id: uuid("id").primaryKey(),
  name: text("name").notNull(),
  clientId: text("client_id").notNull().unique(),
  clientSecretHash: text("client_secret_hash").notNull(),
  ownerUserId: uuid("owner_user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  scopes: jsonb("scopes").notNull().default([]),
  isActive: boolean("is_active").notNull().default(true),
  lastUsedAt: timestamp("last_used_at", { withTimezone: true }),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  index("idx_tool_clients_client_id").on(t.clientId),
  index("idx_tool_clients_owner").on(t.ownerUserId),
]);

// ── User Profiles ────────────────────────────────────────────

export const userProfiles = pgTable("user_profiles", {
  userId: uuid("user_id").primaryKey().references(() => users.id, { onDelete: "cascade" }),
  roleTitle: text("role_title").notNull().default(""),
  bio: text("bio").notNull().default(""),
  expertise: jsonb("expertise").notNull().default([]),
  hobbies: jsonb("hobbies").notNull().default([]),
  privacy: jsonb("privacy").notNull().default({
    bio: true, roleTitle: true, expertise: true, hobbies: true,
  }),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
});

// ── Projects (User data) ─────────────────────────────────────

export const projects = pgTable("projects", {
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  name: text("name").notNull(),
  data: jsonb("data").notNull(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  index("idx_projects_user_id").on(t.userId),
]);

export const projectSettings = pgTable("project_settings", {
  projectId: uuid("project_id").notNull().references(() => projects.id, { onDelete: "cascade" }),
  settingKey: text("setting_key").notNull(),
  value: text("value").notNull(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  primaryKey({ columns: [t.projectId, t.settingKey] }),
]);

// ── Service Registry ─────────────────────────────────────────

export const serviceRegistry = pgTable("service_registry", {
  id: uuid("id").primaryKey(),
  code: text("code").notNull().unique(),
  name: text("name").notNull(),
  serviceSecretHash: text("service_secret_hash").notNull(),
  endpointUrl: text("endpoint_url").notNull(),
  scopes: jsonb("scopes").notNull().default([]),
  isActive: boolean("is_active").notNull().default(true),
  lastConnectedAt: timestamp("last_connected_at", { withTimezone: true }),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
});

export const serviceTickets = pgTable("service_tickets", {
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  serviceId: uuid("service_id").notNull().references(() => serviceRegistry.id, { onDelete: "cascade" }),
  ticketCode: text("ticket_code").notNull().unique(),
  userData: jsonb("user_data").notNull(),
  organizationId: uuid("organization_id"),
  scopes: jsonb("scopes").notNull().default([]),
  expiresAt: timestamp("expires_at", { withTimezone: true }).notNull(),
  consumed: boolean("consumed").notNull().default(false),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  index("idx_service_tickets_code").on(t.ticketCode),
]);

// ── Data Opt-outs ────────────────────────────────────────────

export const userDataOptouts = pgTable("user_data_optouts", {
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  serviceId: text("service_id").notNull(),
  categoryKey: text("category_key").notNull(),
  optedOutAt: timestamp("opted_out_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  primaryKey({ columns: [t.userId, t.serviceId, t.categoryKey] }),
  index("idx_user_data_optouts_user").on(t.userId),
  index("idx_user_data_optouts_user_service").on(t.userId, t.serviceId),
]);

// ── Managed Projects (動的プロジェクト管理) ──────────────────

export const managedProjects = pgTable("managed_projects", {
  key: text("key").primaryKey(),
  /** project_data_<slug> を決める不変の SQL 識別子。key とは独立 (migration 043)。 */
  storageSlug: text("storage_slug").notNull().unique(),
  name: text("name").notNull(),
  description: text("description").notNull().default(""),
  clientId: text("client_id").notNull().unique(),
  clientSecretHash: text("client_secret_hash").notNull(),
  credentialGeneration: integer("credential_generation").notNull().default(0),
  schemaDefinition: jsonb("schema_definition").notNull().default({}),
  isActive: boolean("is_active").notNull().default(true),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  index("idx_managed_projects_client_id").on(t.clientId),
]);

/** project credential を起動時に再発行できる issuer の許可リスト。 */
export const projectCredentialIssuers = pgTable("project_credential_issuers", {
  targetProjectKey: text("target_project_key").notNull()
    .references(() => managedProjects.key, { onDelete: "cascade" }),
  issuerProjectKey: text("issuer_project_key").notNull()
    .references(() => managedProjects.key, { onDelete: "cascade" }),
  isActive: boolean("is_active").notNull().default(true),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  primaryKey({ columns: [t.targetProjectKey, t.issuerProjectKey] }),
  index("idx_project_credential_issuers_issuer").on(t.issuerProjectKey),
]);

/**
 * Ex 等の launcher が発行させた project credential の永続履歴。
 * client secret は一方向 hash のみを保存する。encrypted は旧行の遅延移行専用。
 */
export const projectLaunchCredentials = pgTable("project_launch_credentials", {
  id: uuid("id").primaryKey(),
  targetProjectKey: text("target_project_key").notNull()
    .references(() => managedProjects.key, { onDelete: "cascade" }),
  issuerProjectKey: text("issuer_project_key").notNull()
    .references(() => managedProjects.key, { onDelete: "cascade" }),
  launchId: uuid("launch_id").notNull(),
  clientId: text("client_id").notNull(),
  clientSecretHash: text("client_secret_hash"),
  clientSecretEncrypted: text("client_secret_encrypted"),
  credentialGeneration: integer("credential_generation").notNull().default(0),
  issuedAt: timestamp("issued_at", { withTimezone: true }).notNull().defaultNow(),
  revokedAt: timestamp("revoked_at", { withTimezone: true }),
}, (t) => [
  uniqueIndex("uq_project_launch_credentials_request")
    .on(t.issuerProjectKey, t.targetProjectKey, t.launchId),
  index("idx_project_launch_credentials_target_issued")
    .on(t.targetProjectKey, t.issuedAt),
]);

// ── Relay Pairs (service adapter 同士の peer 許可) ────────────
//
// 2 つの managedProject が直接 WS で繋がる許可リスト.
// bidirectional=TRUE なら A→B / B→A どちらも開通. FALSE なら
// from→to のみ (使い分けは admin UI 側).

export const relayPairs = pgTable("relay_pairs", {
  id: uuid("id").primaryKey().defaultRandom(),
  fromProjectKey: text("from_project_key").notNull()
    .references(() => managedProjects.key, { onDelete: "cascade" }),
  toProjectKey: text("to_project_key").notNull()
    .references(() => managedProjects.key, { onDelete: "cascade" }),
  bidirectional: boolean("bidirectional").notNull().default(true),
  isActive: boolean("is_active").notNull().default(true),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  uniqueIndex("uq_relay_pairs_from_to").on(t.fromProjectKey, t.toProjectKey),
  index("idx_relay_pairs_from").on(t.fromProjectKey),
  index("idx_relay_pairs_to").on(t.toProjectKey),
]);

export const projectDefinitionHistory = pgTable("project_definition_history", {
  id: uuid("id").primaryKey().defaultRandom(),
  projectKey: text("project_key").notNull().references(() => managedProjects.key, { onDelete: "cascade" }),
  definition: jsonb("definition").notNull(),
  version: integer("version").notNull().default(1),
  appliedBy: uuid("applied_by").references(() => users.id),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  index("idx_project_def_history_key").on(t.projectKey),
]);

// ── OIDC Clients (Cernere を IdP とする OpenID Connect RP 登録) ──
// Cloudflare Access 等の Relying Party を登録する。 client_secret は bcrypt
// ハッシュで保存し、 redirect_uris は完全一致でのみ許可する (open redirect 防止)。

export const oidcClients = pgTable("oidc_clients", {
  id: uuid("id").primaryKey().defaultRandom(),
  clientId: text("client_id").notNull().unique(),
  clientSecretHash: text("client_secret_hash").notNull(),
  tokenEndpointAuthMethod: text("token_endpoint_auth_method").notNull().default("client_secret_basic"),
  mcpOnly: boolean("mcp_only").notNull().default(false),
  name: text("name").notNull(),
  // 許可する redirect_uri の完全一致リスト (例: Cloudflare の callback URL)
  redirectUris: jsonb("redirect_uris").notNull().default([]),
  // 許可スコープ (既定 openid email profile)
  scopes: jsonb("scopes").notNull().default(["openid", "email", "profile"]),
  isActive: boolean("is_active").notNull().default(true),
  createdBy: uuid("created_by").references(() => users.id, { onDelete: "set null" }),
  lastUsedAt: timestamp("last_used_at", { withTimezone: true }),
  // 同意の移行モード (off / warn / enforce) と宣言 (管理者所有、migration 070)。
  consentMode: text("consent_mode").notNull().default("off"),
  consent: jsonb("consent"),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  index("idx_oidc_clients_client_id").on(t.clientId),
]);

// ── OIDC Signing Keys (id_token 署名専用 RSA 鍵) ──────────────
// private_key_pem は秘密鍵。 書込みは必ず encryptSecret()、 読出しは decryptSecret()
// を通すこと (auth/oidc-key-repository.ts に集約)。RULE.md §7.2。
// public_key_pem は暗号化も改竄検知もしないので運用参照用。 JWKS に載せる public key は
// 必ず private_key_pem から導出する (auth/oidc-keys.ts)。

export const oidcSigningKeys = pgTable("oidc_signing_keys", {
  id: uuid("id").primaryKey().defaultRandom(),
  kid: text("kid").notNull().unique(),
  privateKeyPem: text("private_key_pem").notNull(),
  publicKeyPem: text("public_key_pem").notNull(),
  isCurrent: boolean("is_current").notNull().default(false),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  retiredAt: timestamp("retired_at", { withTimezone: true }),
}, (t) => [
  uniqueIndex("idx_oidc_signing_keys_current").on(t.isCurrent).where(sql`${t.isCurrent}`),
]);

// ── Project OAuth Tokens (プロジェクト別 OAuth トークンストレージ) ──
// Cernere を個人データの単一情報源とするため、各プロジェクトは
// OAuth refresh/access token を自前で保管せず Cernere に預ける。

export const projectOauthTokens = pgTable("project_oauth_tokens", {
  id: uuid("id").primaryKey().defaultRandom(),
  projectKey: text("project_key").notNull(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  provider: text("provider").notNull(),
  // 機密トークンは保存時に暗号化する (RULE.md §7.2)。書込/読出は必ず
  // project/oauth-token-crypto.ts (encryptToken/decryptToken = encryptSecret 規律) を
  // 経由すること。users.google_access_token/google_refresh_token と同一規律。
  accessToken: text("access_token"),
  refreshToken: text("refresh_token"),
  expiresAt: timestamp("expires_at", { withTimezone: true }),
  tokenType: text("token_type"),
  scope: text("scope"),
  metadata: jsonb("metadata").notNull().default({}),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  uniqueIndex("idx_oauth_tokens_project_user_provider").on(t.projectKey, t.userId, t.provider),
  index("idx_oauth_tokens_project_user").on(t.projectKey, t.userId),
  index("idx_oauth_tokens_project_provider").on(t.projectKey, t.provider),
]);

// ── Volputas Survey Responses ──────────────────────────────────
// Survey definitions stay in Volputas. Cernere owns the authenticated user's
// normalized response and cascades it with the Cernere user identity.

export const volputasSurveyResponses = pgTable("volputas_survey_responses", {
  id: uuid("id").primaryKey().defaultRandom(),
  surveyId: uuid("survey_id").notNull(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  submittedAt: timestamp("submitted_at", { withTimezone: true }).notNull().defaultNow(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  uniqueIndex("uq_volputas_survey_response_survey_user").on(t.surveyId, t.userId),
  index("idx_volputas_survey_responses_user").on(t.userId, t.updatedAt.desc()),
]);

export const volputasSurveyAnswers = pgTable("volputas_survey_answers", {
  responseId: uuid("response_id").notNull()
    .references(() => volputasSurveyResponses.id, { onDelete: "cascade" }),
  questionId: text("question_id").notNull(),
  answerText: text("answer_text"),
  answerInt: integer("answer_int"),
}, (t) => [
  primaryKey({ columns: [t.responseId, t.questionId] }),
  index("idx_volputas_survey_answers_response").on(t.responseId),
  check(
    "chk_volputas_survey_answer_exactly_one",
    sql`(
      (${t.answerText} IS NOT NULL AND ${t.answerInt} IS NULL)
      OR (${t.answerText} IS NULL AND ${t.answerInt} IS NOT NULL)
    )`,
  ),
  check(
    "chk_volputas_survey_answer_question_id",
    sql`${t.questionId} ~ '^[a-z][a-z0-9_-]{0,99}$'`,
  ),
  check(
    "chk_volputas_survey_answer_text_length",
    sql`${t.answerText} IS NULL OR char_length(${t.answerText}) <= 4000`,
  ),
]);

// ── Edge Assertion (Cloudflare Access バイパス認証) ──
// spec/feature/edge-assertion-login.md。 アカウントの正本キーは email で、
// idp_subject は email 変更に追従するための副次インデックス (任意)。

export const edgeIdentities = pgTable("edge_identities", {
  id: uuid("id").primaryKey(),
  provider: text("provider").notNull(),
  teamDomain: text("team_domain").notNull(),
  email: text("email").notNull(),
  idpSubject: text("idp_subject"),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  cfSub: text("cf_sub"),
  cfUserUuid: text("cf_user_uuid"),
  idpType: text("idp_type"),
  idpName: text("idp_name"),
  groups: jsonb("groups").notNull().default([]),
  lastSeenAt: timestamp("last_seen_at", { withTimezone: true }),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [
  uniqueIndex("idx_edge_identities_email").on(t.provider, t.teamDomain, t.email),
  index("idx_edge_identities_user").on(t.userId),
  index("idx_edge_identities_last_seen").on(t.lastSeenAt),
  // 注: (provider, team_domain, idp_subject) の **部分** unique index
  // (idx_edge_identities_subject, WHERE idp_subject IS NOT NULL) は
  // migrations/038_edge_identities.sql 側にだけ存在する。 findIdentityBySubject()
  // が依存する一意性なので、 この表を触るときは 038 も併せて見ること。
]);

export const edgeIdpBindings = pgTable("edge_idp_bindings", {
  projectKey: text("project_key").primaryKey(),
  provider: text("provider").notNull().default("cf_access"),
  teamDomain: text("team_domain").notNull(),
  audTags: jsonb("aud_tags").notNull(),
  subjectClaim: text("subject_claim"),
  allowedEmailDomains: jsonb("allowed_email_domains").notNull(),
  provisioning: text("provisioning").notNull(),
  defaultRole: text("default_role").notNull().default("general"),
  adminGroups: jsonb("admin_groups").notNull().default([]),
  fetchIdentity: boolean("fetch_identity").notNull().default(true),
  requireDeviceCheck: boolean("require_device_check").notNull().default(false),
  isActive: boolean("is_active").notNull().default(true),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
});

/** Enterprise trust configuration is distinct from Cr's personal/system privileges. */
export const enterpriseConnections = pgTable("enterprise_connections", {
  projectKey: text("project_key").primaryKey().references(() => managedProjects.key, { onDelete: "cascade" }),
  organizationId: uuid("organization_id").notNull().references(() => organizations.id, { onDelete: "cascade" }),
  oidcClientId: text("oidc_client_id").notNull().unique().references(() => oidcClients.clientId, { onDelete: "cascade" }),
  teamDomain: text("team_domain").notNull(),
  audience: text("audience").notNull(),
  requireMfa: boolean("require_mfa").notNull().default(true),
  maxAuthenticationAge: integer("max_authentication_age").notNull().default(3600),
  maxSessionSeconds: integer("max_session_seconds").notNull().default(3600),
  isActive: boolean("is_active").notNull().default(false),
  revision: uuid("revision").notNull(),
  updatedAt: timestamp("updated_at", { withTimezone: true }).notNull().defaultNow(),
});

export const enterpriseIdentities = pgTable("enterprise_identities", {
  projectKey: text("project_key").notNull().references(() => enterpriseConnections.projectKey, { onDelete: "cascade" }),
  subjectHash: text("subject_hash").notNull(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  revision: uuid("revision").notNull(),
  isActive: boolean("is_active").notNull().default(true),
}, (t) => [primaryKey({ columns: [t.projectKey, t.subjectHash] }), uniqueIndex("uq_enterprise_identity_user").on(t.projectKey, t.userId)]);

/** 企業認証の対応付けの提案。管理者が確定するまでセッションは出さない。subject は digest のみ。 */
export const enterpriseIdentitySuggestions = pgTable("enterprise_identity_suggestions", {
  projectKey: text("project_key").notNull().references(() => enterpriseConnections.projectKey, { onDelete: "cascade" }),
  subjectHash: text("subject_hash").notNull(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  firstSeenAt: timestamp("first_seen_at", { withTimezone: true }).notNull().defaultNow(),
  lastSeenAt: timestamp("last_seen_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [primaryKey({ columns: [t.projectKey, t.subjectHash] })]);

// ── Service consents (サービス初回ログイン時の権限確認、migration 070) ──
// 利用者 × サービスの最新の同意。subject_kind は project / oidc_client。

export const userServiceConsents = pgTable("user_service_consents", {
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  subjectKind: text("subject_kind").notNull(),
  subjectKey: text("subject_key").notNull(),
  declarationVersion: integer("declaration_version").notNull(),
  granted: jsonb("granted").notNull(),
  denied: jsonb("denied").notNull(),
  decidedAt: timestamp("decided_at", { withTimezone: true }).notNull().defaultNow(),
  revokedAt: timestamp("revoked_at", { withTimezone: true }),
  /** 入力項目 (signup_fields) を見せた版。NULL = まだ見せていない (migration 072) */
  fieldsVersion: integer("fields_version"),
  /** その版で見せた列 (版上げで未表示の新項目だけ聞くため) */
  fieldsSeen: jsonb("fields_seen"),
}, (t) => [primaryKey({ columns: [t.userId, t.subjectKind, t.subjectKey] })]);

/** 同意の判断の監査 (追記のみ)。 */
export const consentDecisions = pgTable("consent_decisions", {
  id: uuid("id").primaryKey(),
  userId: uuid("user_id").notNull().references(() => users.id, { onDelete: "cascade" }),
  subjectKind: text("subject_kind").notNull(),
  subjectKey: text("subject_key").notNull(),
  declarationVersion: integer("declaration_version").notNull(),
  action: text("action").notNull(),
  granted: jsonb("granted").notNull(),
  denied: jsonb("denied").notNull(),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [index("idx_consent_decisions_user").on(t.userId, t.createdAt)]);

// ── Account federation (spec/plan/2026-10-15-account-federation-design.md §2, migration 073) ──

/** 複数のアカウントのまとまり。subject_id はサービスへ渡す固定の利用者番号 (最初のアカウントの user id)。 */
export const accountFederations = pgTable("account_federations", {
  id: uuid("id").primaryKey(),
  subjectId: uuid("subject_id").notNull().unique(),
  primaryUserId: uuid("primary_user_id").notNull().references(() => users.id),
  revision: integer("revision").notNull().default(0),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
});

export const accountFederationMembers = pgTable("account_federation_members", {
  federationId: uuid("federation_id").notNull().references(() => accountFederations.id, { onDelete: "cascade" }),
  userId: uuid("user_id").notNull().unique().references(() => users.id, { onDelete: "cascade" }),
  joinedVia: text("joined_via").notNull(),
  joinedAt: timestamp("joined_at", { withTimezone: true }).notNull().defaultNow(),
}, (t) => [primaryKey({ columns: [t.federationId, t.userId] })]);

/** 連携の監査 (追記のみ)。 */
export const accountFederationEvents = pgTable("account_federation_events", {
  id: uuid("id").primaryKey(),
  federationId: uuid("federation_id").notNull(),
  actorUserId: uuid("actor_user_id"),
  targetUserId: uuid("target_user_id"),
  action: text("action").notNull(),
  createdAt: timestamp("created_at", { withTimezone: true }).notNull().defaultNow(),
});

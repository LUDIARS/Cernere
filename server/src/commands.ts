/**
 * WebSocket コマンドディスパッチャ
 *
 * module_request メッセージを受け取り、ビジネスロジックにルーティングする。
 * 全操作は operation_logs テーブルに記録される。
 *
 * 4 層防御 (CLAUDE.md §1.2 Step 6):
 *   1. トークン検証      — WS upgrade 時に完了済 (resolveWsAuth)
 *   2. Redis TTL 確認    — getUserState で session_expired を弾く
 *   3. ユーザー状態      — state === "logged_in" を要求
 *   4. リソース権限確認  — 各 sub-dispatcher (admin 系等) が個別に実施
 *
 * Layer 2-3 はここで集中ガード。Layer 4 は呼び出し先関数 (例: requireSystemAdmin) に委譲。
 */

import { db } from "./db/connection.js";
import * as schema from "./db/schema.js";
import { eq, and, sql, inArray } from "drizzle-orm";
import { z } from "zod";
import { APPROVAL_REQUIRED } from "./auth/user-access.js";
import { effectiveAccessStatus } from "./federation/subject.js";
import { isAllowedWhilePending } from "./auth/pending-allowlist.js";
import { userAccessCommand } from "./auth/user-access-command.js";
import { AppError } from "./error.js";
import { getUserState, getSession } from "./redis.js";
import { redactSensitive } from "./lib/redact.js";
import { sessionLogLabel } from "./logging/session-label.js";
import { revokeFaceConsents, revokeFacilityFaceConsents } from "./identity/face-consent-store.js";
import { deviceSessionCommand } from "./auth/device-command.js";
import { loginAlertCommand } from "./notify/login-alert-command.js";
import { securityEventCommand } from "./notify/security-event-command.js";
import { recoveryCommand } from "./auth/recovery-command.js";
import { hqTestAccountDeletionEnabled } from "./auth/hq-test-account-deletion.js";
import { canManageOrg, decideAdd, decideRemove, decideRoleChange, type RoleDecision } from "./org/role-policy.js";
import { isEffectiveAdmin, resolveEffectiveRole } from "./federation/effective-role.js";

/**
 * Layer 2-3 を要求しないコマンド (主に「現在ログイン中であることを必須としない」もの).
 * 認証完了直前のセッション初期化や、状態遷移そのものを行うものを除外する.
 */
const PUBLIC_COMMANDS = new Set<string>([
  // ゲスト → 認証済みへの昇格に使う想定があれば追加
]);

export async function dispatch(
  userId: string,
  sessionId: string,
  module: string,
  action: string,
  payload: unknown,
): Promise<unknown> {
  const method = `${capitalize(module)}.${capitalize(action)}`;
  const params = payload ?? {};

  let result: unknown;
  let status = "ok";
  let error: string | undefined;

  try {
    // Layer 2 + 3: Redis 上のユーザー状態が "logged_in" であることを要求.
    // userId が空 (ゲスト) の場合は Layer 4 の呼び出し先で都度判定.
    if (userId && !PUBLIC_COMMANDS.has(method)) {
      const session = await getSession(sessionId);
      if (session?.userId !== userId) throw AppError.unauthorized("Session revoked. Please re-authenticate.");
      const state = await getUserState(userId);
      if (!state) {
        throw AppError.unauthorized("Session expired. Please re-authenticate.");
      }
      if (state.state !== "logged_in") {
        throw AppError.forbidden(`Session not active (state=${state.state})`);
      }
      // 許可待ちは本人用の操作だけ (許可制 案 A)。locked は getSession の時点で拒否済み。
      // 連携しているアカウントは主の許可状態に従う (spec/plan/2026-10-15-account-federation-design.md §3)。
      if (await effectiveAccessStatus(userId) !== "active" && !isAllowedWhilePending(userId, module, action, payload)) {
        throw AppError.withCode(403, APPROVAL_REQUIRED, "This account is waiting for approval. Request access from Cernere.");
      }
    }

    result = await execute(userId, sessionId, module, action, payload as Record<string, unknown> | undefined);
  } catch (err) {
    status = "error";
    error = (err as Error).message;
    throw err;
  } finally {
    // operation_logs は監査要件上、書き込み失敗を握り潰さず log + メトリクス出力する.
    try {
      await db.insert(schema.operationLogs).values({
        id: crypto.randomUUID(),
        userId,
        sessionId: sessionLogLabel(sessionId),
        method,
        // 機密値 (token/secret/password 等) はキー名ベースでマスクしてから記録する。
        // Rejected workload input may hide a private key in a nominally public field.
        params: module === "workload_authority" || module === "mcp_device" ? { redacted: true } : redactSensitive(params),
        status,
        error: error ?? null,
      });
    } catch (logErr) {
      console.error("[operation_logs] insert failed (audit trail at risk):",
        logErr instanceof Error ? logErr.message : logErr);
    }
  }

  return result;
}

async function execute(
  userId: string,
  sessionId: string,
  module: string,
  action: string,
  payload?: Record<string, unknown>,
): Promise<unknown> {
  switch (module) {
    case "workload_authority": {
      await requireSystemAdmin(userId);
      const { workloadAdminCommand } = await import("./workload/admin-command.js");
      return workloadAdminCommand(action, payload);
    }
    case "device_session": return deviceSessionCommand(userId, sessionId, action, payload);
    case "login_alert": return loginAlertCommand(userId, action, payload);
    case "security_event": return securityEventCommand(userId, action);
    case "user_access": return userAccessCommand(userId, action, payload);
    case "account_recovery": return recoveryCommand(userId, action, payload);
    case "enterprise": {
      await requireSystemAdmin(userId);
      const { enterpriseAdminCommand } = await import("./enterprise/admin-command.js");
      return enterpriseAdminCommand(action, payload);
    }
    case "discord_bot": {
      // system admin 専用。判定は requireSystemAdmin を渡してコマンド側の入口で行う。
      const { discordBotSettingsCommand, defaultDiscordBotCommandDeps } = await import("./vob/discord-bot-settings-command.js");
      return discordBotSettingsCommand(userId, action, payload, defaultDiscordBotCommandDeps(requireSystemAdmin));
    }
    case "organization": return organizationCmd(userId, action, payload);
    case "member": return memberCmd(userId, action, payload);
    case "project_definition": return projectDefCmd(userId, action, payload);
    case "org_project": return orgProjectCmd(userId, action, payload);
    case "glab_membership": {
      // GLab の入会・OB 切り替えと GitHub チーム管理 (spec/feature/glab-membership-github.md)。
      const { glabMembershipCommand } = await import("./glab/glab-membership-command.js");
      const { glabRuntime } = await import("./glab/glab-github-runtime.js");
      const store = await import("./glab/membership-store.js");
      const { config: glabConfig, client } = glabRuntime();
      return glabMembershipCommand({
        config: glabConfig,
        client,
        actorRole: async (actorId, orgId) => {
          if (await requireSystemAdmin(actorId).then(() => true, () => false)) return "system_admin";
          return memberRole(orgId, actorId);
        },
        list: store.listGlabMembers,
        save: store.saveGlabMembership,
        recordSync: store.recordGithubSync,
        now: () => new Date(),
      }, userId, action, payload);
    }
    case "user": return userCmd(userId, action, payload);
    case "profile": return profileCmd(userId, action, payload);
    case "managed_project": return managedProjectCmd(userId, action, payload);
    case "oidc_client": return oidcClientCmd(userId, action, payload);
    case "mcp_connector": {
      await requireSystemAdmin(userId);
      const { mcpConnectorCommand } = await import("./mcp-oauth/connector-command.js");
      return mcpConnectorCommand(action, payload);
    }
    case "mcp_grant": {
      const { mcpGrantCommand } = await import("./mcp-oauth/grant-command.js");
      return mcpGrantCommand(userId, action, payload, requireSystemAdmin);
    }
    case "mcp_device": {
      const { mcpDeviceCommand } = await import("./mcp-oauth/device-command.js");
      return mcpDeviceCommand(userId, action, payload);
    }
    case "edge_idp": return edgeIdpCmd(userId, action, payload);
    case "oidc_keys": return oidcKeysCmd(userId, action, payload);
    case "consent": {
      // 本人の「サービスの権限」。decide / revoke は action proof (ws/handler) を通ってからここへ来る。
      // 同意記録は連携番号で持つ (spec/plan/2026-10-15-account-federation-design.md §3)。
      const { consentCommand } = await import("./consent/command.js");
      const { serviceSubjectId } = await import("./federation/subject.js");
      return consentCommand(await serviceSubjectId(userId), action, payload);
    }
    case "signup_fields": {
      // サービス経由で始めた人のオンボーディング (戻り先のサービスの入力項目)。本人の行だけを読み書きする。
      const { signupFieldsCommand } = await import("./signup-fields/command.js");
      // サインアップ入力はサービスのデータ (project_data の行) と同意記録に結び付くので連携番号で扱う (account-federation §3)。
      return signupFieldsCommand(await subjectOf(userId), action, payload);
    }
    default:
      throw AppError.badRequest(`Unknown module: ${module}`);
  }
}

// -- Organization --

async function organizationCmd(userId: string, action: string, p?: Record<string, unknown>): Promise<unknown> {
  switch (action) {
    case "list": {
      const memberships = await db.select({ orgId: schema.organizationMembers.organizationId, role: schema.organizationMembers.role })
        .from(schema.organizationMembers).where(eq(schema.organizationMembers.userId, userId));
      const orgIds = memberships.map((m) => m.orgId);
      if (orgIds.length === 0) return [];
      const orgs = await db.select().from(schema.organizations)
        .where(inArray(schema.organizations.id, orgIds));
      // 自分のロールを添える (UI がリーダー以上にだけ「組織」メニューを出すため)。
      const roleByOrg = new Map(memberships.map((m) => [m.orgId, m.role]));
      return orgs.map((org) => ({ ...org, myRole: roleByOrg.get(org.id) ?? "member" }));
    }
    case "get": {
      const orgId = requireStr(p, "organizationId");
      await requireOrgVisibility(userId, orgId);
      const org = await db.select().from(schema.organizations)
        .where(eq(schema.organizations.id, orgId)).limit(1);
      if (org.length === 0) throw AppError.notFound("Organization not found");
      return org[0];
    }
    case "create": {
      await requireSystemAdmin(userId);
      const name = requireStr(p, "name");
      const slug = requireStr(p, "slug");
      const description = optStr(p, "description") ?? "";
      const id = crypto.randomUUID();
      const now = new Date();
      await db.insert(schema.organizations).values({
        id, name, slug, description, createdBy: userId, createdAt: now, updatedAt: now,
      });
      await db.insert(schema.organizationMembers).values({
        organizationId: id, userId, role: "owner", joinedAt: now,
      });
      return { id, name, slug, description, createdBy: userId, createdAt: now.toISOString() };
    }
    case "presence": {
      const orgId = requireStr(p, "organizationId");
      await requireOrgVisibility(userId, orgId);
      const { getOrgPresence } = await import("./ws/events.js");
      return getOrgPresence(orgId);
    }
    case "update": {
      await requireSystemAdmin(userId);
      const orgId = requireStr(p, "organizationId");
      await db.update(schema.organizations).set({
        name: requireStr(p, "name"),
        description: optStr(p, "description"),
        updatedAt: new Date(),
      }).where(eq(schema.organizations.id, orgId));
      return { ok: true };
    }
    case "delete": {
      await requireSystemAdmin(userId);
      const orgId = requireStr(p, "organizationId");
      await revokeFacilityFaceConsents(orgId, "left_facility");
      await db.delete(schema.organizations).where(eq(schema.organizations.id, orgId));
      return { ok: true };
    }
    default: throw AppError.badRequest(`Unknown organization action: ${action}`);
  }
}

// -- Member --

async function memberCmd(userId: string, action: string, p?: Record<string, unknown>): Promise<unknown> {
  switch (action) {
    case "list": {
      const orgId = requireStr(p, "organizationId");
      const viewerRole = await requireOrgVisibility(userId, orgId);
      // メールアドレスはメンバー管理ができる人にだけ見せる (一般メンバーには出さない)。
      const showEmail = canManageOrg(viewerRole);
      const members = await db.select({
        userId: schema.organizationMembers.userId,
        role: schema.organizationMembers.role,
        joinedAt: schema.organizationMembers.joinedAt,
        login: schema.users.login,
        displayName: schema.users.displayName,
        avatarUrl: schema.users.avatarUrl,
        email: schema.users.email,
      }).from(schema.organizationMembers)
        .innerJoin(schema.users, eq(schema.organizationMembers.userId, schema.users.id))
        .where(eq(schema.organizationMembers.organizationId, orgId));
      return showEmail ? members : members.map(({ email: _email, ...rest }) => rest);
    }
    case "add": {
      const orgId = requireStr(p, "organizationId");
      const targetUserId = requireStr(p, "userId");
      const role = optStr(p, "role") ?? "member";
      enforce(decideAdd(await orgActor(userId, orgId), role));
      await db.insert(schema.organizationMembers).values({
        organizationId: orgId, userId: targetUserId, role, joinedAt: new Date(),
      });
      return { ok: true };
    }
    case "update_role": {
      const orgId = requireStr(p, "organizationId");
      const targetUserId = requireStr(p, "userId");
      const role = requireStr(p, "role");
      const actor = await orgActor(userId, orgId);
      const current = await memberRole(orgId, targetUserId);
      if (!current) throw AppError.notFound("Member not found");
      enforce(decideRoleChange(actor, current, role));
      await db.update(schema.organizationMembers).set({ role })
        .where(and(
          eq(schema.organizationMembers.organizationId, orgId),
          eq(schema.organizationMembers.userId, targetUserId),
        ));
      return { ok: true };
    }
    case "remove": {
      const orgId = requireStr(p, "organizationId");
      const targetUserId = requireStr(p, "userId");
      if (targetUserId !== userId) {
        const current = await memberRole(orgId, targetUserId);
        if (!current) throw AppError.notFound("Member not found");
        enforce(decideRemove(await orgActor(userId, orgId), current));
      }
      await revokeFaceConsents(targetUserId, orgId, "left_facility");
      await db.delete(schema.organizationMembers)
        .where(and(
          eq(schema.organizationMembers.organizationId, orgId),
          eq(schema.organizationMembers.userId, targetUserId),
        ));
      return { ok: true };
    }
    default: throw AppError.badRequest(`Unknown member action: ${action}`);
  }
}

// -- ProjectDefinition --

async function projectDefCmd(userId: string, action: string, p?: Record<string, unknown>): Promise<unknown> {
  switch (action) {
    case "list":
      return db.select().from(schema.projectDefinitions);
    case "get": {
      const id = requireStr(p, "id");
      const rows = await db.select().from(schema.projectDefinitions)
        .where(eq(schema.projectDefinitions.id, id)).limit(1);
      if (rows.length === 0) throw AppError.notFound("Project definition not found");
      return rows[0];
    }
    case "create": {
      await requireSystemAdmin(userId);
      const id = crypto.randomUUID();
      const now = new Date();
      await db.insert(schema.projectDefinitions).values({
        id,
        code: requireStr(p, "code"),
        name: requireStr(p, "name"),
        dataSchema: p?.dataSchema ?? {},
        commands: p?.commands ?? [],
        pluginRepository: optStr(p, "pluginRepository") ?? "",
        createdAt: now, updatedAt: now,
      });
      return { id };
    }
    case "update": {
      await requireSystemAdmin(userId);
      const id = requireStr(p, "id");
      await db.update(schema.projectDefinitions).set({
        name: requireStr(p, "name"),
        dataSchema: p?.dataSchema ?? {},
        commands: p?.commands ?? [],
        pluginRepository: optStr(p, "pluginRepository"),
        updatedAt: new Date(),
      }).where(eq(schema.projectDefinitions.id, id));
      return { ok: true };
    }
    case "delete": {
      await requireSystemAdmin(userId);
      await db.delete(schema.projectDefinitions).where(eq(schema.projectDefinitions.id, requireStr(p, "id")));
      return { ok: true };
    }
    default: throw AppError.badRequest(`Unknown project_definition action: ${action}`);
  }
}

// -- OrganizationProject --

async function orgProjectCmd(userId: string, action: string, p?: Record<string, unknown>): Promise<unknown> {
  switch (action) {
    case "list": {
      const orgId = requireStr(p, "organizationId");
      await requireOrgVisibility(userId, orgId);
      const rows = await db.select().from(schema.organizationProjects)
        .innerJoin(schema.projectDefinitions,
          eq(schema.organizationProjects.projectDefinitionId, schema.projectDefinitions.id))
        .where(eq(schema.organizationProjects.organizationId, orgId));
      return rows.map((r) => r.project_definitions);
    }
    case "enable": {
      const orgId = requireStr(p, "organizationId");
      await requireOrgManager(userId, orgId);
      await db.insert(schema.organizationProjects).values({
        organizationId: orgId,
        projectDefinitionId: requireStr(p, "projectDefinitionId"),
      });
      return { ok: true };
    }
    case "disable": {
      const orgId = requireStr(p, "organizationId");
      await requireOrgManager(userId, orgId);
      await db.delete(schema.organizationProjects).where(and(
        eq(schema.organizationProjects.organizationId, orgId),
        eq(schema.organizationProjects.projectDefinitionId, requireStr(p, "projectDefinitionId")),
      ));
      return { ok: true };
    }
    default: throw AppError.badRequest(`Unknown org_project action: ${action}`);
  }
}

// -- User --

async function userCmd(userId: string, action: string, p?: Record<string, unknown>): Promise<unknown> {
  switch (action) {
    case "test_account_deletion":
      return { enabled: hqTestAccountDeletionEnabled(process.env) };
    case "get": {
      const targetId = requireStr(p, "userId");
      const rows = await db.select().from(schema.users)
        .where(eq(schema.users.id, targetId)).limit(1);
      if (rows.length === 0) throw AppError.notFound("User not found");
      const u = rows[0];
      // メールと role は本人と system admin にだけ返す (誰でも作れるアカウントから全員の連絡先を集めさせない)。
      const privileged = targetId === userId || await isSystemAdmin(userId);
      return privileged
        ? { id: u.id, login: u.login, displayName: u.displayName, avatarUrl: u.avatarUrl, email: u.email, role: await resolveEffectiveRole(u.id, u.role) }
        : { id: u.id, login: u.login, displayName: u.displayName, avatarUrl: u.avatarUrl };
    }
    case "search": {
      const query = requireStr(p, "query");
      if (query.length < 2) throw AppError.badRequest("Query must be at least 2 characters");
      // ILIKE のワイルドカード (%/_) を literal 化 — 入力でのパターン注入によるユーザ列挙を防ぐ
      const escaped = query.replace(/[\\%_]/g, (ch) => "\\" + ch);
      const pattern = '%' + escaped + '%';
      // メールでの検索とメールの表示は system admin だけ (メールは任意の MFA 用で、公開情報ではない)。
      const admin = await isSystemAdmin(userId);
      const rows = await db.select({
        id: schema.users.id,
        login: schema.users.login,
        displayName: schema.users.displayName,
        avatarUrl: schema.users.avatarUrl,
        email: schema.users.email,
      }).from(schema.users)
        .where(admin
          ? sql`(${schema.users.login} ILIKE ${pattern} OR ${schema.users.displayName} ILIKE ${pattern} OR ${schema.users.email} ILIKE ${pattern})`
          : sql`(${schema.users.login} ILIKE ${pattern} OR ${schema.users.displayName} ILIKE ${pattern})`)
        .limit(10);
      return admin ? rows : rows.map(({ email: _email, ...rest }) => rest);
    }
    case "get_profile": {
      // 他ユーザーの公開プロフィール (privacy フィルタ付き)
      const targetId = requireStr(p, "userId");
      const userRows = await db.select().from(schema.users)
        .where(eq(schema.users.id, targetId)).limit(1);
      if (userRows.length === 0) throw AppError.notFound("User not found");
      const u = userRows[0];

      const profileRows = await db.select().from(schema.userProfiles)
        .where(eq(schema.userProfiles.userId, targetId)).limit(1);
      const profile = profileRows[0];
      const privacy = (profile?.privacy ?? { bio: true, roleTitle: true, expertise: true, hobbies: true }) as Record<string, boolean>;

      return {
        userId: u.id, displayName: u.displayName, avatarUrl: u.avatarUrl,
        roleTitle: privacy.roleTitle ? (profile?.roleTitle ?? "") : undefined,
        bio: privacy.bio ? (profile?.bio ?? "") : undefined,
        expertise: privacy.expertise ? (profile?.expertise ?? []) : undefined,
        hobbies: privacy.hobbies ? (profile?.hobbies ?? []) : undefined,
      };
    }
    case "delete_account": {
      if (p?.hqTest === true) {
        if (!hqTestAccountDeletionEnabled(process.env)) throw AppError.forbidden("Test account deletion is unavailable");
        if (p.userId !== undefined || p.confirmation !== "DELETE") {
          throw AppError.badRequest("Confirm deletion of your own test account with DELETE");
        }
      }
      // right to be forgotten — Cernere 一カ所で個人データを完全消去する。
      // 既定は自分自身の削除。他ユーザを対象にする場合のみ system admin を要求。
      const targetId = optStr(p, "userId") ?? userId;
      if (targetId !== userId) {
        await requireSystemAdmin(userId);
      }
      const svc = await import("./project/service.js");
      return svc.deleteUserAccount(targetId);
    }
    default:
      throw AppError.badRequest(`Unknown user action: ${action}`);
  }
}

// -- Profile (自分のプロフィール) --

async function profileCmd(userId: string, action: string, p?: Record<string, unknown>): Promise<unknown> {
  switch (action) {
    case "get": {
      const rows = await db.select().from(schema.userProfiles)
        .where(eq(schema.userProfiles.userId, userId)).limit(1);
      if (rows.length === 0) {
        return {
          userId, roleTitle: "", bio: "", expertise: [], hobbies: [],
          privacy: { bio: true, roleTitle: true, expertise: true, hobbies: true },
        };
      }
      return rows[0];
    }
    case "set_display_name": {
      // 名前は初回ログインの後に入れる (SPEC-DISPLAY-NAME-DEFERRED)。本人が付けた名前は IdP 等で上書きしない。
      const parsed = z.object({ displayName: z.string().trim().min(1).max(80) }).strict().safeParse(p);
      if (!parsed.success) throw AppError.badRequest("displayName must be 1-80 characters");
      await db.update(schema.users).set({
        displayName: parsed.data.displayName,
        displayNameSource: "user",
        updatedAt: new Date(),
      }).where(eq(schema.users.id, userId));
      return { displayName: parsed.data.displayName };
    }
    case "update": {
      const now = new Date();
      const existing = await db.select({ userId: schema.userProfiles.userId })
        .from(schema.userProfiles).where(eq(schema.userProfiles.userId, userId)).limit(1);

      if (existing.length === 0) {
        await db.insert(schema.userProfiles).values({
          userId,
          roleTitle: optStr(p, "roleTitle") ?? "",
          bio: optStr(p, "bio") ?? "",
          expertise: (p?.expertise as string[]) ?? [],
          hobbies: (p?.hobbies as string[]) ?? [],
          privacy: { bio: true, roleTitle: true, expertise: true, hobbies: true },
          createdAt: now, updatedAt: now,
        });
      } else {
        const updates: Record<string, unknown> = { updatedAt: now };
        if (p?.roleTitle !== undefined) updates.roleTitle = p.roleTitle;
        if (p?.bio !== undefined) updates.bio = p.bio;
        if (p?.expertise !== undefined) updates.expertise = p.expertise;
        if (p?.hobbies !== undefined) updates.hobbies = p.hobbies;
        await db.update(schema.userProfiles).set(updates)
          .where(eq(schema.userProfiles.userId, userId));
      }

      const rows = await db.select().from(schema.userProfiles)
        .where(eq(schema.userProfiles.userId, userId)).limit(1);
      return rows[0];
    }
    case "update_privacy": {
      const privacy = p?.privacy as Record<string, boolean> | undefined;
      if (!privacy) throw AppError.badRequest("privacy object is required");
      const now = new Date();

      const existing = await db.select({ userId: schema.userProfiles.userId })
        .from(schema.userProfiles).where(eq(schema.userProfiles.userId, userId)).limit(1);

      if (existing.length === 0) {
        await db.insert(schema.userProfiles).values({
          userId, privacy, createdAt: now, updatedAt: now,
        });
      } else {
        await db.update(schema.userProfiles).set({ privacy, updatedAt: now })
          .where(eq(schema.userProfiles.userId, userId));
      }
      return { ok: true };
    }
    case "list_optouts": {
      const rows = await db.select().from(schema.userDataOptouts)
        .where(eq(schema.userDataOptouts.userId, userId));
      return rows.map((r) => ({
        serviceId: r.serviceId, categoryKey: r.categoryKey,
        optedOutAt: r.optedOutAt.toISOString(),
      }));
    }
    case "optout": {
      const serviceId = requireStr(p, "serviceId");
      const categoryKey = requireStr(p, "categoryKey");
      await db.insert(schema.userDataOptouts).values({
        userId, serviceId, categoryKey, optedOutAt: new Date(),
      }).onConflictDoNothing();

      // 実データ削除 (core の personality カテゴリ)
      if (serviceId === "core" && categoryKey === "personality") {
        const existing = await db.select({ userId: schema.userProfiles.userId })
          .from(schema.userProfiles).where(eq(schema.userProfiles.userId, userId)).limit(1);
        if (existing.length > 0) {
          await db.update(schema.userProfiles).set({
            roleTitle: "",
            bio: "",
            expertise: [],
            hobbies: [],
            updatedAt: new Date(),
          }).where(eq(schema.userProfiles.userId, userId));
        }
      }

      return { ok: true };
    }
    case "remove_optout": {
      const serviceId = requireStr(p, "serviceId");
      const categoryKey = requireStr(p, "categoryKey");
      await db.delete(schema.userDataOptouts).where(and(
        eq(schema.userDataOptouts.userId, userId),
        eq(schema.userDataOptouts.serviceId, serviceId),
        eq(schema.userDataOptouts.categoryKey, categoryKey),
      ));
      return { ok: true };
    }
    default:
      throw AppError.badRequest(`Unknown profile action: ${action}`);
  }
}

// -- ManagedProject (WS session only) --

async function subjectOf(userId: string): Promise<string> {
  const { serviceSubjectId } = await import("./federation/subject.js");
  return serviceSubjectId(userId);
}

async function managedProjectCmd(userId: string, action: string, p?: Record<string, unknown>): Promise<unknown> {
  const svc = await import("./project/service.js");

  switch (action) {
    case "list":
      return svc.listProjects();
    case "get":
      return svc.getProject(requireStr(p, "key"));
    case "templates":
      return svc.listServiceTemplates();
    case "get_template":
      return svc.getServiceTemplate(requireStr(p, "key"));
    case "register": {
      await requireSystemAdmin(userId);
      return svc.registerProject(p, userId);
    }
    case "delete": {
      await requireSystemAdmin(userId);
      return svc.deleteProject(requireStr(p, "key"));
    }
    case "update_schema": {
      await requireSystemAdmin(userId);
      return svc.updateProjectSchema(requireStr(p, "key"), p, userId);
    }
    case "rotate_secret": {
      await requireSystemAdmin(userId);
      return svc.rotateProjectSecret(requireStr(p, "key"));
    }
    case "definition_history":
      return svc.getDefinitionHistory(requireStr(p, "key"));
    // サービスのデータとモジュールの opt-out はサービスへ渡す番号 (連携番号) で持つ (account-federation §3)。
    case "list_optouts":
      return svc.listModuleOptouts(await subjectOf(userId), requireStr(p, "projectKey"));
    case "optout": {
      return svc.setModuleOptout(await subjectOf(userId), requireStr(p, "projectKey"), requireStr(p, "moduleKey"));
    }
    case "remove_optout": {
      return svc.removeModuleOptout(await subjectOf(userId), requireStr(p, "projectKey"), requireStr(p, "moduleKey"));
    }
    case "my_data":
      return svc.getUserProjectData(await subjectOf(userId), requireStr(p, "projectKey"));
    case "my_data_all":
      return svc.listAllUserProjectData(await subjectOf(userId));
    case "overview":
      return svc.listUserProjectsOverview(await subjectOf(userId));
    case "open_url":
      return svc.issueProjectOpenUrl(userId, requireStr(p, "projectKey"));
    case "connections":
      return svc.getProjectConnectionDetail(requireStr(p, "projectKey"));
    default:
      throw AppError.badRequest(`Unknown managed_project action: ${action}`);
  }
}

// -- OIDC Client (IdP として登録する RP の管理、 admin 専用) --

async function oidcClientCmd(userId: string, action: string, p?: Record<string, unknown>): Promise<unknown> {
  await requireSystemAdmin(userId);
  const svc = await import("./oidc/clients.js");

  switch (action) {
    case "list":
      return svc.listClients();
    case "register":
      // 戻り値に平文 client_secret を 1 度だけ含む (再取得不可)。
      return svc.registerClient(p, userId);
    case "rotate_secret":
      return svc.rotateSecret(requireStr(p, "clientId"));
    case "update_redirect_uris":
      return svc.updateRedirectUris(requireStr(p, "clientId"), p?.redirectUris ?? p?.redirect_uris);
    case "enable":
      return svc.setActive(requireStr(p, "clientId"), true);
    case "disable":
      return svc.setActive(requireStr(p, "clientId"), false);
    case "update_consent":
      // 同意の移行モードと宣言 (管理者所有)。宣言は client の scopes を上限に検証する。
      return svc.updateConsent(requireStr(p, "clientId"), p?.consentMode ?? p?.consent_mode, p?.consent);
    default:
      throw AppError.badRequest(`Unknown oidc_client action: ${action}`);
  }
}

// -- Edge IdP (Cloudflare Access バイパス認証の binding 管理、 admin 専用) --
// spec/feature/edge-assertion-login.md §11。 purge_user は破壊的なので
// action proof (passkey step-up) を WS 層で要求している。

async function edgeIdpCmd(userId: string, action: string, p?: Record<string, unknown>): Promise<unknown> {
  await requireSystemAdmin(userId);

  switch (action) {
    case "list": {
      const svc = await import("./project/edge-bindings.js");
      return svc.listBindings();
    }
    case "register": {
      const svc = await import("./project/edge-bindings.js");
      return svc.registerBinding(p);
    }
    case "update": {
      const svc = await import("./project/edge-bindings.js");
      return svc.updateBinding(requireStr(p, "projectKey"), p ?? {});
    }
    case "enable": {
      const svc = await import("./project/edge-bindings.js");
      return svc.setBindingActive(requireStr(p, "projectKey"), true);
    }
    case "disable": {
      const svc = await import("./project/edge-bindings.js");
      return svc.setBindingActive(requireStr(p, "projectKey"), false);
    }
    case "stale_identities": {
      const svc = await import("./project/edge-offboarding.js");
      const days = p?.days === undefined ? undefined : Number(p.days);
      return svc.listStaleIdentities(days);
    }
    case "purge_user": {
      const svc = await import("./project/edge-offboarding.js");
      return svc.purgeEdgeUser(requireStr(p, "userId"), requireStr(p, "confirmEmail"));
    }
    default:
      throw AppError.badRequest(`Unknown edge_idp action: ${action}`);
  }
}

// -- OIDC 署名鍵 (JWKS) の状態参照、 admin 専用 --
// 鍵そのものは env / Excubitor Vault、 または DB (oidc_signing_keys) で管理する
// (解決順とローテーション手順は spec/setup/oidc-provider.md)。
// ここでは admin GUI が現行 kid / 公開中の旧 kid を可視化するための読み取りのみ提供する。

async function oidcKeysCmd(userId: string, action: string, _p?: Record<string, unknown>): Promise<unknown> {
  await requireSystemAdmin(userId);
  const { getOidcKeyStatus } = await import("./auth/oidc-keys.js");

  switch (action) {
    case "status":
      return getOidcKeyStatus();
    default:
      throw AppError.badRequest(`Unknown oidc_keys action: ${action}`);
  }
}

// -- Helpers --

function requireStr(p: Record<string, unknown> | undefined, key: string): string {
  const v = p?.[key];
  if (typeof v !== "string" || !v) throw AppError.badRequest(`${key} is required`);
  return v;
}

function optStr(p: Record<string, unknown> | undefined, key: string): string | undefined {
  const v = p?.[key];
  return typeof v === "string" ? v : undefined;
}

function capitalize(s: string): string {
  return s.charAt(0).toUpperCase() + s.slice(1);
}

/** system admin か。連携していれば主の role で決める (account-federation §3.1)。 */
async function isSystemAdmin(userId: string): Promise<boolean> {
  return isEffectiveAdmin(userId);
}

async function requireSystemAdmin(userId: string): Promise<void> {
  if (!await isEffectiveAdmin(userId)) throw AppError.forbidden("System admin required");
}


/**
 * 組織の中身 (詳細・在席・メンバー・有効プロジェクト) はメンバーか system admin にだけ見せる。
 * パスキーのみ認証で誰でも即時にアカウントを作れるため、非メンバーの閲覧を許さない。
 * 戻り値はメンバーとしての role (system admin で非メンバーなら "system_admin")。
 */
async function requireOrgVisibility(userId: string, orgId: string): Promise<string> {
  const rows = await db.select({ role: schema.organizationMembers.role })
    .from(schema.organizationMembers)
    .where(and(
      eq(schema.organizationMembers.organizationId, orgId),
      eq(schema.organizationMembers.userId, userId),
    )).limit(1);
  if (rows[0]) return rows[0].role;
  await requireSystemAdmin(userId).catch(() => { throw AppError.notFound("Organization not found"); });
  return "system_admin";
}

async function memberRole(orgId: string, userId: string): Promise<string | null> {
  const rows = await db.select({ role: schema.organizationMembers.role })
    .from(schema.organizationMembers)
    .where(and(
      eq(schema.organizationMembers.organizationId, orgId),
      eq(schema.organizationMembers.userId, userId),
    )).limit(1);
  return rows[0]?.role ?? null;
}

/** 組織に対する呼び出し元の立場。メンバーでも system admin でもなければ 403。 */
async function orgActor(userId: string, orgId: string): Promise<string> {
  const role = await memberRole(orgId, userId);
  if (role) return role;
  await requireSystemAdmin(userId).catch(() => { throw AppError.forbidden("Insufficient organization permissions"); });
  return "system_admin";
}

async function requireOrgManager(userId: string, orgId: string): Promise<void> {
  if (!canManageOrg(await orgActor(userId, orgId))) throw AppError.forbidden("Insufficient organization permissions");
}

function enforce(decision: RoleDecision): void {
  if (!decision.ok) throw AppError.forbidden(decision.reason);
}

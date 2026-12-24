/**
 * プロジェクト管理ビジネスロジック
 *
 * WS コマンドから呼び出される。REST は公開しない。
 */

import fs from "node:fs";
import path from "node:path";
import { eq, and, desc, sql } from "drizzle-orm";
import { db } from "../db/connection.js";
import * as dbSchema from "../db/schema.js";
import { config } from "../config.js";
import { AppError } from "../error.js";
import { projectDefinitionSchema, type ProjectDefinition } from "./schema.js";
import { migrateProjectSchema } from "./schema-migrator.js";
import { allocateStorageSlug, storageTableFromRow } from "./storage-resolver.js";
import { encryptToken, decryptToken } from "./oauth-token-crypto.js";
import * as cache from "./user-data-cache.js";
import { getAllProjectStatus, getProjectConnections, getProjectStatus } from "../ws/project-registry.js";
import { issueProjectSecret } from "./credentials.js";
import type { DeliverProjectCredentials } from "./credential-delivery.js";
import { toUserDataParameter } from "./user-data-parameter.js";
import { validateConsentDeclaration } from "../consent/declaration.js";
import { capsFromProjectDefinition } from "../consent/permission-keys.js";
import { validateSignupFieldsDeclaration } from "../signup-fields/declaration.js";
import { loadSharedProjectDefinitions, sourceProjectsOf } from "../signup-fields/sources.js";
import { isCompositeOrigin } from "./composite-origin-policy.js";

// ── Project definition helpers ───────────────────────────────

/**
 * schema_definition.endpoint.frontend_url を取り出す.
 * Hub Shell (Memoria 等) が .well-known/ludiars-app.json を probe する
 * ために list / overview に同梱する.
 */
function extractFrontendUrl(def: unknown): string | null {
  const fu = (def as ProjectDefinition | null | undefined)?.endpoint?.frontend_url;
  return typeof fu === "string" && fu.length > 0 ? fu : null;
}

// ── Service Templates ────────────────────────────────────────

function getServiceDir(): string {
  const candidates = [
    path.resolve(process.cwd(), "..", "server", "service"),
    path.resolve(process.cwd(), "service"),
    path.resolve("/app", "server", "service"),
  ];
  return candidates.find((d) => fs.existsSync(d)) ?? candidates[0];
}

/** 対応サービス一覧 (service/ 以下のディレクトリ名、_template 除外) */
export function listServiceTemplates(): Array<{ key: string; name: string; description: string }> {
  const dir = getServiceDir();
  if (!fs.existsSync(dir)) return [];

  return fs.readdirSync(dir)
    .filter((d) => d !== "_template" && fs.statSync(path.join(dir, d)).isDirectory())
    .map((d) => {
      const schemaPath = path.join(dir, d, "schema.json");
      if (!fs.existsSync(schemaPath)) return null;
      try {
        const json = JSON.parse(fs.readFileSync(schemaPath, "utf-8"));
        return {
          key: json.project?.key ?? d,
          name: json.project?.name ?? d,
          description: json.project?.description ?? "",
        };
      } catch {
        return { key: d, name: d, description: "" };
      }
    })
    .filter(Boolean) as Array<{ key: string; name: string; description: string }>;
}

/** サービステンプレートの schema.json を取得 */
export function getServiceTemplate(key: string): ProjectDefinition {
  const dir = getServiceDir();
  const schemaPath = path.join(dir, key, "schema.json");

  if (!fs.existsSync(schemaPath)) {
    // _template をフォールバック
    const templatePath = path.join(dir, "_template", "schema.json");
    if (!fs.existsSync(templatePath)) {
      throw AppError.notFound(`Service template '${key}' not found`);
    }
    const json = JSON.parse(fs.readFileSync(templatePath, "utf-8"));
    return projectDefinitionSchema.parse(json);
  }

  const json = JSON.parse(fs.readFileSync(schemaPath, "utf-8"));
  const parsed = projectDefinitionSchema.safeParse(json);
  if (!parsed.success) {
    throw AppError.internal(`Invalid template schema for '${key}': ${parsed.error.issues[0]?.message}`);
  }
  return parsed.data;
}

// ── Project CRUD ─────────────────────────────────────────────

export async function listProjects() {
  const rows = await db.select({
    key: dbSchema.managedProjects.key,
    name: dbSchema.managedProjects.name,
    description: dbSchema.managedProjects.description,
    isActive: dbSchema.managedProjects.isActive,
    createdAt: dbSchema.managedProjects.createdAt,
    schemaDefinition: dbSchema.managedProjects.schemaDefinition,
  }).from(dbSchema.managedProjects);

  // 接続レジストリ (in-memory) から WS 接続状態をマージ
  const statusMap = getAllProjectStatus();
  return rows.map((p) => {
    const s = statusMap.get(p.key);
    const { schemaDefinition, ...rest } = p;
    return {
      ...rest,
      // Hub Shell が manifest probe するための frontend URL.
      // schema_definition.endpoint.frontend_url から派生し、 未設定なら null.
      frontendUrl: extractFrontendUrl(schemaDefinition),
      connectionCount: s?.connectionCount ?? 0,
      lastConnectedAt: s?.lastConnectedAt ?? null,
      lastDisconnectedAt: s?.lastDisconnectedAt ?? null,
    };
  });
}

/**
 * 個別プロジェクトの WS 接続詳細 (admin 用).
 * connections: 現在 OPEN な接続を全件 (clientId / connectedAt 付き).
 */
export async function getProjectConnectionDetail(projectKey: string) {
  const proj = await db.select({ key: dbSchema.managedProjects.key })
    .from(dbSchema.managedProjects)
    .where(eq(dbSchema.managedProjects.key, projectKey)).limit(1);
  if (proj.length === 0) throw AppError.notFound("Project not found");

  const status = getProjectStatus(projectKey);
  return {
    ...status,
    connections: getProjectConnections(projectKey).map((c) => ({
      connectionId: c.connectionId,
      clientId: c.clientId,
      connectedAt: c.connectedAt,
    })),
  };
}

export async function getProject(key: string) {
  const rows = await db.select().from(dbSchema.managedProjects)
    .where(eq(dbSchema.managedProjects.key, key)).limit(1);
  if (rows.length === 0) throw AppError.notFound("Project not found");

  const p = rows[0];
  const def = p.schemaDefinition as ProjectDefinition;

  // カラムの module フィールドからモジュール別にグルーピング
  const columnsByModule: Record<string, Array<{ name: string; type: string; description?: string }>> = {};
  if (def?.user_data?.columns) {
    for (const [colName, col] of Object.entries(def.user_data.columns)) {
      const mod = col.module ?? "default";
      if (!columnsByModule[mod]) columnsByModule[mod] = [];
      columnsByModule[mod].push({ name: colName, type: col.type, description: col.description });
    }
  }

  return {
    key: p.key,
    name: p.name,
    description: p.description,
    clientId: p.clientId,
    schemaDefinition: p.schemaDefinition,
    columnsByModule,
    isActive: p.isActive,
    createdAt: p.createdAt,
    updatedAt: p.updatedAt,
  };
}

// ── Schema Export (定義 shape のみ, project_data_<key> 実データには触れない) ──
//
// Foedus (クロスサービス契約/PII レビューア) が、コミット済み JSON の代わりに
// レビュー時にライブでプロジェクトのスキーマ定義 (shape) を取得するための
// 読み取り専用ヘルパー。 managedProjects のみ問い合わせ、動的テーブル
// (project_data_*) には一切アクセスしない。

export interface ProjectSchemaExport {
  key: string;
  name: string;
  description: string;
  schemaDefinition: ProjectDefinition;
}

/**
 * key 指定時: そのプロジェクトを isActive を問わず返す (getProject と同じ挙動 —
 *   明示的に狙って呼んでいるので inactive でも隠さない)。見つからなければ 404。
 * key 省略時: listProjects と同じ「全件 select → isActive で絞る」 方式で
 *   active プロジェクトのみ返す。
 */
export async function exportProjectSchemaDefinitions(key?: string): Promise<ProjectSchemaExport[]> {
  const cols = {
    key: dbSchema.managedProjects.key,
    name: dbSchema.managedProjects.name,
    description: dbSchema.managedProjects.description,
    schemaDefinition: dbSchema.managedProjects.schemaDefinition,
    isActive: dbSchema.managedProjects.isActive,
  };

  if (key) {
    const rows = await db.select(cols).from(dbSchema.managedProjects)
      .where(eq(dbSchema.managedProjects.key, key)).limit(1);
    if (rows.length === 0) throw AppError.notFound("Project not found");
    return rows.map((r) => ({
      key: r.key,
      name: r.name,
      description: r.description,
      schemaDefinition: r.schemaDefinition as ProjectDefinition,
    }));
  }

  const rows = await db.select(cols).from(dbSchema.managedProjects);
  return rows
    .filter((r) => r.isActive)
    .map((r) => ({
      key: r.key,
      name: r.name,
      description: r.description,
      schemaDefinition: r.schemaDefinition as ProjectDefinition,
    }));
}

export async function registerProject(payload: unknown, userId?: string, deliverCredentials?: DeliverProjectCredentials) {
  let definition: ProjectDefinition;

  const parsed = projectDefinitionSchema.safeParse(payload);
  if (!parsed.success) {
    throw AppError.badRequest(`Invalid project definition: ${parsed.error.issues.map((i) => i.message).join(", ")}`);
  }
  definition = parsed.data;
  assertCompositeRegistration(definition);
  // 登録 (管理者) でも同意の宣言は上限の内側に限る。
  assertConsentDeclaration(definition, null);
  await assertSignupFieldsDeclaration(definition, definition, null);

  // 既存チェック
  const existing = await db.select().from(dbSchema.managedProjects)
    .where(eq(dbSchema.managedProjects.key, definition.project.key))
    .limit(1);

  if (existing.length > 0) {
    if (!existing[0].isActive) {
      await db.update(dbSchema.managedProjects).set({
        isActive: true,
        name: definition.project.name,
        description: definition.project.description,
        schemaDefinition: definition,
        updatedAt: new Date(),
      }).where(eq(dbSchema.managedProjects.key, definition.project.key));

      const result = await migrateProjectSchema(definition.project.key, definition);
      await saveDefinitionHistory(definition.project.key, definition, userId);
      return { message: "Project reactivated", key: definition.project.key, columnsAdded: result.columnsAdded };
    }
    throw AppError.conflict(`Project '${definition.project.key}' already exists`);
  }

  const clientId = `proj_${definition.project.key}_${crypto.randomUUID().slice(0, 8)}`;
  const { clientSecret, clientSecretHash } = await issueProjectSecret();
  // storage slug は発行時に固定し以後変えない。key を変えても表は動かない (migration 043)。
  const storageSlug = await allocateStorageSlug(definition.project.key);

  // Do not change DB state until the consuming service's Vault has accepted the credentials.
  await deliverCredentials?.({ key: definition.project.key, clientId, clientSecret });

  await db.insert(dbSchema.managedProjects).values({
    key: definition.project.key,
    storageSlug,
    name: definition.project.name,
    description: definition.project.description,
    clientId,
    clientSecretHash,
    schemaDefinition: definition,
  });

  const result = await migrateProjectSchema(definition.project.key, definition);
  await saveDefinitionHistory(definition.project.key, definition, userId);

  return {
    message: "Project registered",
    key: definition.project.key,
    name: definition.project.name,
    clientId,
    clientSecret,
    tableCreated: result.created,
    columnsAdded: result.columnsAdded,
  };
}

/**
 * managed project の long-lived secret を再発行する。
 * 平文はこの戻り値で一度だけ返し、DB には bcrypt hash だけを保存する。
 */
export async function rotateProjectSecret(key: string, deliverCredentials?: DeliverProjectCredentials) {
  const rows = await db.select({
    key: dbSchema.managedProjects.key,
    clientId: dbSchema.managedProjects.clientId,
  }).from(dbSchema.managedProjects)
    .where(eq(dbSchema.managedProjects.key, key)).limit(1);
  if (rows.length === 0) throw AppError.notFound("Project not found");

  const { clientSecret, clientSecretHash } = await issueProjectSecret();
  await deliverCredentials?.({ key, clientId: rows[0].clientId, clientSecret });
  await db.update(dbSchema.managedProjects).set({
    clientSecretHash,
    // 作り直す前の資格で受け取った token と接続を、使えなくする。
    credentialGeneration: sql`${dbSchema.managedProjects.credentialGeneration} + 1`,
    updatedAt: new Date(),
  }).where(eq(dbSchema.managedProjects.key, key));

  return {
    message: "Project secret rotated",
    key: rows[0].key,
    clientId: rows[0].clientId,
    clientSecret,
  };
}

export async function deleteProject(key: string) {
  const rows = await db.select({ key: dbSchema.managedProjects.key })
    .from(dbSchema.managedProjects).where(eq(dbSchema.managedProjects.key, key)).limit(1);
  if (rows.length === 0) throw AppError.notFound("Project not found");

  await db.update(dbSchema.managedProjects).set({
    isActive: false,
    updatedAt: new Date(),
  }).where(eq(dbSchema.managedProjects.key, key));

  return { message: "Project deactivated", key };
}

/**
 * payload.project に key / name が無ければ既存 managed_project の値で補う。
 * 呼び出し側が明示した値は上書きしない。
 */
export function withExistingProjectMeta(
  payload: unknown,
  existing: { key: string; name: string; description: string },
): unknown {
  if (!payload || typeof payload !== "object" || Array.isArray(payload)) return payload;
  const body = payload as Record<string, unknown>;
  if (body.project !== undefined && (
    body.project === null
    || typeof body.project !== "object"
    || Array.isArray(body.project)
  )) return payload;
  const project = (body.project ?? {}) as Record<string, unknown>;
  return {
    ...body,
    project: {
      key: existing.key,
      name: existing.name,
      ...(existing.description ? { description: existing.description } : {}),
      ...project,
    },
  };
}

/**
 * partial update で省略された既存フィールドを保持する。
 * data_sharing / identity_claims / service_scopes / profile_access / onsite_mfa / consent_mode は管理者所有なので、project auto-sync で消さない。
 * consent (同意の宣言)・signup_fields (入力項目の宣言) も user_data だけを送る auto-sync で消さない。
 */
export function preserveExistingDefinitionFields(
  definition: ProjectDefinition,
  existing: ProjectDefinition | null | undefined,
): ProjectDefinition {
  if (!existing) return definition;

  return {
    ...definition,
    project: {
      ...definition.project,
      ...(!definition.project.description && existing.project?.description
        ? { description: existing.project.description }
        : {}),
    },
    ...(definition.endpoint === undefined && existing.endpoint !== undefined
      ? { endpoint: existing.endpoint }
      : {}),
    ...(definition.data_sharing === undefined && existing.data_sharing !== undefined
      ? { data_sharing: existing.data_sharing }
      : {}),
    ...(definition.identity_claims === undefined && existing.identity_claims !== undefined
      ? { identity_claims: existing.identity_claims }
      : {}),
    ...(definition.composite_origins === undefined && existing.composite_origins !== undefined
      ? { composite_origins: existing.composite_origins }
      : {}),
    ...(definition.hub_url === undefined && existing.hub_url !== undefined
      ? { hub_url: existing.hub_url }
      : {}),
    ...(definition.service_operations === undefined && existing.service_operations !== undefined
      ? { service_operations: existing.service_operations }
      : {}),
    ...(definition.profile_access === undefined && existing.profile_access !== undefined
      ? { profile_access: existing.profile_access }
      : {}),
    ...(definition.service_scopes === undefined && existing.service_scopes !== undefined
      ? { service_scopes: existing.service_scopes }
      : {}),
    ...(definition.onsite_mfa === undefined && existing.onsite_mfa !== undefined
      ? { onsite_mfa: existing.onsite_mfa }
      : {}),
    ...(definition.consent === undefined && existing.consent !== undefined
      ? { consent: existing.consent }
      : {}),
    ...(definition.consent_mode === undefined && existing.consent_mode !== undefined
      ? { consent_mode: existing.consent_mode }
      : {}),
    ...(definition.signup_fields === undefined && existing.signup_fields !== undefined
      ? { signup_fields: existing.signup_fields }
      : {}),
  };
}

/**
 * 同意の宣言を上限 (管理者所有フィールドを合成した後の定義) と保存済みの版で検証する。
 * 上限外の権限・版の後退・版を据え置いた権限の変更は保存しない (設計書 §3)。
 */
export function assertConsentDeclaration(definition: ProjectDefinition, existing: ProjectDefinition | null | undefined): void {
  if (definition.consent === undefined) return;
  const previous = existing?.consent ?? null;
  const checked = validateConsentDeclaration(definition.consent, capsFromProjectDefinition(definition),
    previous?.version ?? null, previous);
  if (!checked.ok) throw AppError.badRequest(`Invalid consent declaration: ${checked.errors.join("; ")}`);
}

export function assertCompositeRegistration(definition: ProjectDefinition): void {
  const key = definition.project.key;
  if (definition.composite_origins?.some(origin => !isCompositeOrigin(origin, key, config.isDevelopment))) {
    throw AppError.badRequest("composite_origins must contain canonical HTTPS origins (development exceptions require cernere-test)");
  }
  if (definition.hub_url !== undefined && !isCompositeOrigin(definition.hub_url, key, config.isDevelopment)) {
    throw AppError.badRequest("hub_url must be a canonical HTTPS origin");
  }
}

/**
 * 入力項目の宣言を列定義と同意の宣言で検証する (spec/plan/2026-10-15-service-signup-fields-design.md §2)。
 * 送られてきた宣言だけを見る。保存済みの宣言を残す auto-sync で列が消えても更新は止めない
 * (消えた列は判定 (signup-fields/requirement.ts) で聞かなくなる)。
 * `project` を書いた項目 (共有を受けている列、§8) は共有元の現在の定義で検証する。
 */
export async function assertSignupFieldsDeclaration(
  submitted: ProjectDefinition,
  merged: ProjectDefinition,
  existing: ProjectDefinition | null | undefined,
): Promise<void> {
  if (submitted.signup_fields === undefined) return;
  const ownKey = submitted.project.key;
  const sources = await loadSharedProjectDefinitions(sourceProjectsOf(submitted.signup_fields, ownKey));
  const checked = validateSignupFieldsDeclaration(submitted.signup_fields, submitted.user_data?.columns ?? {},
    merged.consent ?? null, existing?.signup_fields?.version ?? null, { ownKey, sources });
  if (!checked.ok) throw AppError.badRequest(`Invalid signup_fields declaration: ${checked.errors.join("; ")}`);
}

export async function updateProjectSchema(key: string, payload: unknown, userId?: string) {
  const rows = await db.select().from(dbSchema.managedProjects)
    .where(eq(dbSchema.managedProjects.key, key)).limit(1);
  if (rows.length === 0) throw AppError.notFound("Project not found");

  // partial-update セマンティクス: プロジェクト側の起動時 auto-sync は
  // `{ user_data }` だけを送ってくる (project.name を持たない)。既存行の
  // name / description を補ってから検証し、宣言経路が 400 で落ちないようにする。
  const parsed = projectDefinitionSchema.safeParse(withExistingProjectMeta(payload, rows[0]));
  if (!parsed.success) {
    throw AppError.badRequest(`Invalid definition: ${parsed.error.issues.map((i) => `${i.path.join(".") || "(root)"}: ${i.message}`).join("; ")}`);
  }
  let definition = parsed.data;

  if (definition.project.key !== key) {
    throw AppError.badRequest("Project key in body does not match request key");
  }

  const oldDef = rows[0].schemaDefinition as ProjectDefinition;
  // DDL より先に宣言を検証する (上限は管理者所有フィールドを合成した後の定義で見る)。
  const merged = preserveExistingDefinitionFields(definition, oldDef);
  assertCompositeRegistration(merged);
  assertConsentDeclaration(merged, oldDef);
  await assertSignupFieldsDeclaration(definition, merged, oldDef);

  const result = await migrateProjectSchema(key, definition);

  const oldColumns = oldDef?.user_data?.columns ?? {};
  const newColumns = definition.user_data?.columns ?? {};

  // 新定義から消えたカラムは「論理削除」扱い (CLAUDE.md ルール: DROP しない)
  // 旧定義をマージして _deleted: true フラグを立てる
  for (const colName of Object.keys(oldColumns)) {
    if (!(colName in newColumns)) {
      if (!definition.user_data) definition.user_data = { columns: {} };
      definition.user_data.columns[colName] = {
        ...oldColumns[colName],
        _deleted: true,
      };
    }
  }

  // payload に top-level field が無ければ旧値を保持 (partial-update セマンティクス).
  // サービスの起動時 auto-sync は user_data のみ送ってくるが、その際に
  // 既存の endpoint と管理者所有の grant を消してしまわないようにする。
  definition = preserveExistingDefinitionFields(definition, oldDef);

  const updated = await db.update(dbSchema.managedProjects).set({
    name: definition.project.name,
    description: definition.project.description,
    schemaDefinition: definition,
    updatedAt: new Date(),
  }).where(and(
    eq(dbSchema.managedProjects.key, key),
    eq(dbSchema.managedProjects.schemaDefinition, rows[0].schemaDefinition),
  )).returning({ key: dbSchema.managedProjects.key });
  // An auto-sync that started before an administrator revoked a grant must not restore it.
  // DDL is additive/idempotent; a caller can retry against the latest definition.
  if (updated.length === 0) throw AppError.conflict("Project definition changed; reload and retry");

  await saveDefinitionHistory(key, definition, userId);
  await cache.invalidateProject(key);

  return { message: "Schema updated", key, columnsAdded: result.columnsAdded };
}

// ── Definition History ───────────────────────────────────────

async function saveDefinitionHistory(projectKey: string, definition: ProjectDefinition, userId?: string) {
  // 最新バージョン番号を取得
  const latest = await db.select({ version: dbSchema.projectDefinitionHistory.version })
    .from(dbSchema.projectDefinitionHistory)
    .where(eq(dbSchema.projectDefinitionHistory.projectKey, projectKey))
    .orderBy(desc(dbSchema.projectDefinitionHistory.version))
    .limit(1);

  const nextVersion = (latest[0]?.version ?? 0) + 1;

  await db.insert(dbSchema.projectDefinitionHistory).values({
    projectKey,
    definition,
    version: nextVersion,
    appliedBy: userId ?? null,
  });
}

export async function getDefinitionHistory(projectKey: string) {
  return db.select({
    id: dbSchema.projectDefinitionHistory.id,
    version: dbSchema.projectDefinitionHistory.version,
    definition: dbSchema.projectDefinitionHistory.definition,
    appliedBy: dbSchema.projectDefinitionHistory.appliedBy,
    createdAt: dbSchema.projectDefinitionHistory.createdAt,
  }).from(dbSchema.projectDefinitionHistory)
    .where(eq(dbSchema.projectDefinitionHistory.projectKey, projectKey))
    .orderBy(desc(dbSchema.projectDefinitionHistory.version));
}

// ── Module-level Opt-out ─────────────────────────────────────

export async function listModuleOptouts(userId: string, projectKey: string) {
  return db.select().from(dbSchema.userDataOptouts)
    .where(and(
      eq(dbSchema.userDataOptouts.userId, userId),
      eq(dbSchema.userDataOptouts.serviceId, projectKey),
    ));
}

/**
 * プロジェクト・モジュール単位のオプトアウト。
 * 1. userDataOptouts テーブルにレコード記録
 * 2. project_data_{storage_slug} の該当モジュールのカラムを NULL にクリア
 *    - 元の値は _deleted_columns JSONB に退避 (監査目的)
 */
export async function setModuleOptout(userId: string, projectKey: string, moduleKey: string) {
  const categoryKey = `module:${moduleKey}`;

  // 1. オプトアウト記録
  await db.insert(dbSchema.userDataOptouts).values({
    userId,
    serviceId: projectKey,
    categoryKey,
  }).onConflictDoNothing();

  // 2. 該当モジュールのデータを実削除 (NULL化 + _deleted_columns に退避)
  const projRows = await db.select().from(dbSchema.managedProjects)
    .where(eq(dbSchema.managedProjects.key, projectKey)).limit(1);
  if (projRows.length === 0) {
    return { message: "Opted out (no project)", projectKey, moduleKey };
  }
  const definition = projRows[0].schemaDefinition as ProjectDefinition;
  const columns = definition.user_data?.columns ?? {};
  const moduleCols = Object.entries(columns)
    .filter(([, col]) => col.module === moduleKey && !col._deleted)
    .map(([name]) => name);

  if (moduleCols.length > 0) {
    const tableName = storageTableFromRow(projRows[0]);
    const { default: postgres } = await import("postgres");
    const sqlClient = postgres(config.databaseUrl, { max: 1 });
    try {
      // 既存の _deleted_columns をマージして、該当カラムの値を退避してから NULL 化
      const selectCols = ["_deleted_columns", ...moduleCols]
        .map((c) => `"${c}"`).join(", ");
      const rows = await sqlClient.unsafe(
        `SELECT ${selectCols} FROM "${tableName}" WHERE user_id = $1`,
        [userId],
      );
      if (rows.length > 0) {
        const current = (rows[0]._deleted_columns ?? {}) as Record<string, unknown>;
        const backup: Record<string, unknown> = { ...current };
        for (const c of moduleCols) {
          if (rows[0][c] !== null && rows[0][c] !== undefined) {
            backup[c] = rows[0][c];
          }
        }

        // NULL 化 + _deleted_columns 更新
        const setClauses = moduleCols.map((c) => `"${c}" = NULL`);
        // Column names are SQL identifiers; only the backup and user ID are bound values.
        setClauses.push(`_deleted_columns = $1::jsonb`);
        setClauses.push(`updated_at = NOW()`);
        await sqlClient.unsafe(
          `UPDATE "${tableName}" SET ${setClauses.join(", ")} WHERE user_id = $2`,
          [JSON.stringify(backup), userId],
        );
      }
    } catch (err) {
      throw new Error(
        `[optout] データ NULL 化失敗 (${projectKey}/${moduleKey}): ${err instanceof Error ? err.message : String(err)}`,
      );
    } finally {
      await sqlClient.end();
    }
  }

  // 3. opt-out したプロジェクトに預けてある OAuth トークンを失効・削除する。
  //    「個人データ単一情報源 → 一カ所削除で全失効」(oauth-token-storage.md:7-9) を
  //    成立させる中核。これが無いと opt-out 後もサービスは get_oauth_token で
  //    トークンを取得し続けられてしまう。
  await db.delete(dbSchema.projectOauthTokens).where(and(
    eq(dbSchema.projectOauthTokens.projectKey, projectKey),
    eq(dbSchema.projectOauthTokens.userId, userId),
  ));

  await cache.invalidate(userId, projectKey);
  return { message: "Opted out", projectKey, moduleKey, deletedColumns: moduleCols };
}

/**
 * アカウント削除 (right to be forgotten)。指定ユーザの個人データを Cernere から
 * 完全消去する。users 行を削除すると FK ON DELETE CASCADE により以下が連鎖削除される:
 *   refresh_sessions / verification_codes / trusted_devices / passkeys /
 *   organization_members / tool_clients / user_profiles / projects /
 *   service_tickets / user_data_optouts / project_oauth_tokens /
 *   project_data_<storage_slug> (各動的テーブルも user_id ON DELETE CASCADE)。
 *
 * CASCADE を持たない参照は削除をブロックするため明示的に先処理する:
 *   - operation_logs.user_id (no action) → 監査ログごと purge (個人データ/トークン
 *     混入を残さない。FLOW-L1 対応)。
 *   - definition_history.applied_by (nullable, no action) → NULL 化 (admin 操作履歴
 *     はユーザ個人データではないため記録自体は残す)。
 *
 * 注: organizations.created_by は NOT NULL かつ CASCADE 無し。org 作成は system admin
 * 専用操作なので一般ユーザ削除では発火しない。admin が org 作成者のまま自己削除を
 * 試みた場合は FK 制約で fail-closed (無言で部分削除しない)。
 */
export async function deleteUserAccount(
  userId: string,
): Promise<{ ok: true; userId: string }> {
  const userRows = await db.select({ id: dbSchema.users.id })
    .from(dbSchema.users).where(eq(dbSchema.users.id, userId)).limit(1);
  if (userRows.length === 0) {
    throw AppError.notFound("User not found");
  }

  // 顔テンプレートの物理削除より先に既知の FK blocker を確認する。ここを後回しに
  // すると、組織所有者の退会が失敗したのに生体登録だけ失われる部分削除になる。
  const ownedOrganizations = await db.select({ id: dbSchema.organizations.id })
    .from(dbSchema.organizations)
    .where(eq(dbSchema.organizations.createdBy, userId))
    .limit(1);
  if (ownedOrganizations.length > 0) {
    throw AppError.conflict("User owns organizations and cannot be deleted");
  }

  const { revokeFaceConsents } = await import("../identity/face-consent-store.js");
  await revokeFaceConsents(userId, undefined, "account_deleted");
  await db.transaction(async (tx) => {
    // 監査ログを purge (token/PII が params に残らないよう、かつ FK ブロック解消)。
    await tx.delete(dbSchema.operationLogs)
      .where(eq(dbSchema.operationLogs.userId, userId));
    // admin 操作履歴の作成者参照を外す (履歴自体は保持)。
    await tx.update(dbSchema.projectDefinitionHistory)
      .set({ appliedBy: null })
      .where(eq(dbSchema.projectDefinitionHistory.appliedBy, userId));
    // 連携から外す (主のまま消すと primary_user_id の FK で止まる。account-federation §4.3)。
    const { detachForAccountDeletion } = await import("../federation/store.js");
    await detachForAccountDeletion(tx, userId);
    // users 削除で残りは CASCADE 連鎖。
    await tx.delete(dbSchema.users).where(eq(dbSchema.users.id, userId));
  });

  return { ok: true, userId };
}

export async function removeModuleOptout(userId: string, projectKey: string, moduleKey: string) {
  const categoryKey = `module:${moduleKey}`;
  await db.delete(dbSchema.userDataOptouts).where(and(
    eq(dbSchema.userDataOptouts.userId, userId),
    eq(dbSchema.userDataOptouts.serviceId, projectKey),
    eq(dbSchema.userDataOptouts.categoryKey, categoryKey),
  ));
  // 注: 削除済みのデータは復元しない (オプトアウト撤回後も以前のデータは戻らない)
  return { message: "Opt-out removed", projectKey, moduleKey };
}

// ── User Data per Project ───────────────────────────────────

/**
 * プロジェクトに保存されている自分のデータを取得する。
 * Data ページで「このプロジェクトが私のどんなデータを持っているか」を
 * ユーザーが確認するために使う。
 */
export interface UserProjectData {
  projectKey: string;
  projectName: string;
  schema: Record<string, { type: string; module?: string; description?: string }>;
  data: Record<string, unknown> | null;
}

export async function getUserProjectData(userId: string, projectKey: string): Promise<UserProjectData> {
  const cached = await cache.getCached<UserProjectData>(userId, projectKey);
  if (cached) return cached;

  const proj = await db.select().from(dbSchema.managedProjects)
    .where(eq(dbSchema.managedProjects.key, projectKey)).limit(1);
  if (proj.length === 0) throw AppError.notFound("Project not found");

  const definition = proj[0].schemaDefinition as ProjectDefinition;
  const columns = definition.user_data?.columns ?? {};

  // 表名は key ではなく行の storage_slug から (検証は storage-slug.ts)
  const tableName = storageTableFromRow(proj[0]);

  // テーブルに保存されている自分のデータを取得
  let data: Record<string, unknown> | null = null;
  try {
    const rows = await db.execute(sql.raw(
      `SELECT * FROM ${tableName} WHERE user_id = '${userId.replace(/'/g, "''")}' LIMIT 1`,
    )) as unknown as Array<Record<string, unknown>> | { rows: Array<Record<string, unknown>> };
    const rowList = Array.isArray(data) ? data : (rows as { rows: Array<Record<string, unknown>> }).rows ?? rows;
    if (Array.isArray(rowList) && rowList.length > 0) {
      data = rowList[0];
    }
  } catch {
    // テーブル未作成等は無視して null を返す
    data = null;
  }

  const result: UserProjectData = {
    projectKey: proj[0].key,
    projectName: proj[0].name,
    schema: columns,
    data,
  };
  await cache.setCached(userId, projectKey, result);
  return result;
}

/**
 * ユーザーダッシュボード向け: ユーザーデータスキーマを持つプロジェクトの
 * 一覧を返す。"利用中" (inUse) はユーザーが 1 カラム以上の値を持つかで判定する。
 *
 * connectionCount / lastConnectedAt は project_credentials WS の生存状態を
 * 表す (ダッシュボードの「使用中」表示はこの値を優先する)。
 */
export interface UserProjectOverview {
  key: string;
  name: string;
  description: string;
  isActive: boolean;
  /** ユーザーデータカラム総数 (論理削除除く) */
  totalColumns: number;
  /** うち値がセットされているカラム数 */
  filledColumns: number;
  /** 利用中か (filledColumns > 0) */
  inUse: boolean;
  /** 現在 project_credentials で繋いでいる接続数 (Cernere プロセスローカル) */
  connectionCount: number;
  /** 直近に接続が確立したタイムスタンプ */
  lastConnectedAt: Date | null;
  /**
   * Hub Shell が .well-known/ludiars-app.json を probe するための frontend URL.
   * schema_definition.endpoint.frontend_url から派生、 未設定なら null.
   */
  frontendUrl: string | null;
}

/**
 * 認証済みユーザー向けに、プロジェクトのフロントエンド URL と
 * authCode を発行する。フロントから別タブで開き、遷移先で
 * `/api/auth/exchange { code }` を叩いて accessToken に交換する想定。
 */
export async function issueProjectOpenUrl(
  userId: string,
  projectKey: string,
): Promise<{ url: string } | { consentRequired: true; consentUrl: string }> {
  const proj = await db.select().from(dbSchema.managedProjects)
    .where(eq(dbSchema.managedProjects.key, projectKey)).limit(1);
  if (proj.length === 0) throw AppError.notFound("Project not found");
  if (!proj[0].isActive) throw AppError.badRequest("Project is inactive");

  const def = proj[0].schemaDefinition as ProjectDefinition;
  const frontendUrl = def?.endpoint?.frontend_url;
  if (!frontendUrl) throw AppError.badRequest("Project has no frontend_url configured");

  // The destination owns PKCE initiation. A dashboard cannot manufacture a verifier
  // for another service's browser session, so navigation never carries a bearer code.
  const { projectCompositeTarget } = await import("../auth/composite-redirect.js");
  await projectCompositeTarget(proj[0].clientId, frontendUrl);
  return { url: frontendUrl };
}

export async function listUserProjectsOverview(userId: string): Promise<UserProjectOverview[]> {
  const projects = await db.select().from(dbSchema.managedProjects)
    .where(eq(dbSchema.managedProjects.isActive, true));

  const overviews: UserProjectOverview[] = [];
  for (const proj of projects) {
    const definition = proj.schemaDefinition as ProjectDefinition;
    const columns = definition?.user_data?.columns ?? {};
    const activeColumns = Object.entries(columns).filter(([, col]) => !col._deleted);

    // ユーザーデータスキーマを持たないプロジェクトは表示対象外
    if (activeColumns.length === 0) continue;

    let filled = 0;
    try {
      const ud = await getUserProjectData(userId, proj.key);
      if (ud.data) {
        for (const [colName] of activeColumns) {
          const v = ud.data[colName];
          if (v !== null && v !== undefined && v !== "") filled++;
        }
      }
    } catch {
      // 個別プロジェクトの取得失敗はスキップ扱い
    }

    const status = getProjectStatus(proj.key);
    overviews.push({
      key: proj.key,
      name: proj.name,
      description: proj.description,
      isActive: proj.isActive,
      totalColumns: activeColumns.length,
      filledColumns: filled,
      inUse: filled > 0,
      connectionCount: status.connectionCount,
      lastConnectedAt: status.lastConnectedAt,
      frontendUrl: extractFrontendUrl(definition),
    });
  }
  return overviews;
}

/** 自分が有効化しているすべてのプロジェクトについて保持データを取得 */
export async function listAllUserProjectData(userId: string) {
  const projects = await db.select().from(dbSchema.managedProjects)
    .where(eq(dbSchema.managedProjects.isActive, true));

  const result = [];
  for (const proj of projects) {
    try {
      const data = await getUserProjectData(userId, proj.key);
      result.push(data);
    } catch {
      // 個別プロジェクトの取得失敗はスキップ
    }
  }
  return result;
}

// ── プロジェクトクライアント向け User Data API ─────────────────
// Schedula 等の外部サービスが /ws/project 経由で呼び出す想定。
// 書き込みはカラム単位の opt-out 状況を判定し、オプトアウト中は拒否する。

/**
 * 「ユーザがそのプロジェクトを使い始めた」タイミングで
 * `project_data_<storage_slug>` に空行を確保する.
 *
 * トリガ:
 *   - Cernere ダッシュボードの「開く」 (issueProjectOpenUrl)
 *   - 各サービス側での composite 認証 (auth_session.projectKey が判明している場合)
 *
 * 既存行があれば NO-OP (ON CONFLICT DO NOTHING).
 * project が user_data スキーマを持たない場合や DB エラー時は warn のみで握り潰す
 * (本筋の認証フローを巻き込まないため).
 */
export async function ensureUserProjectRow(userId: string, projectKey: string): Promise<void> {
  // 行の user_id はサービスへ渡す番号 (連携していれば連携番号、spec/plan/2026-10-15-account-federation-design.md §3)。
  // 呼び出し元はアカウントの id を渡す。番号の解決は冪等なので、番号を渡されても同じ行になる。
  const { serviceSubjectId } = await import("../federation/subject.js");
  const subject = await serviceSubjectId(userId);
  let proj;
  try {
    proj = await db.select().from(dbSchema.managedProjects)
      .where(eq(dbSchema.managedProjects.key, projectKey)).limit(1);
  } catch (err) {
    console.warn(`[project-data] ensureUserProjectRow: project lookup failed (${projectKey}):`, err);
    return;
  }
  if (proj.length === 0 || !proj[0].isActive) return;

  const def = proj[0].schemaDefinition as ProjectDefinition;
  const columns = def?.user_data?.columns ?? {};
  const hasActive = Object.values(columns).some((c) => !c._deleted);
  if (!hasActive) return; // user_data 定義なし → row 不要

  const tableName = storageTableFromRow(proj[0]);
  const { default: postgres } = await import("postgres");
  const sqlClient = postgres(config.databaseUrl, { max: 1 });
  try {
    await sqlClient.unsafe(
      `INSERT INTO "${tableName}" (user_id) VALUES ($1) ON CONFLICT (user_id) DO NOTHING`,
      [subject],
    );
  } catch (err) {
    console.warn(`[project-data] ensureUserProjectRow failed (${projectKey}):`, err);
  } finally {
    await sqlClient.end();
  }
}

/** 安全なカラム名チェック */
function assertSafeColumn(name: string): void {
  if (!/^[a-z][a-z0-9_:]{0,127}$/i.test(name)) {
    throw AppError.badRequest(`Invalid column name: ${name}`);
  }
}

type ProjectColumns = Record<string, { type: string; module?: string; _deleted?: boolean }>;

/**
 * managed_projects を 1 回だけ引き、宣言済み列と storage 表名を返す。
 * 表名は key ではなく行の storage_slug から解決する (migration 043)。
 */
async function loadProjectStorage(
  projectKey: string,
): Promise<{ tableName: string; schemaColumns: ProjectColumns }> {
  const proj = await db.select().from(dbSchema.managedProjects)
    .where(eq(dbSchema.managedProjects.key, projectKey)).limit(1);
  if (proj.length === 0) throw AppError.notFound("Project not found");
  const definition = proj[0].schemaDefinition as ProjectDefinition;
  return {
    tableName: storageTableFromRow(proj[0]),
    schemaColumns: (definition.user_data?.columns ?? {}) as ProjectColumns,
  };
}

/**
 * プロジェクトクライアント向け: 特定ユーザの指定カラムのみ取得。
 * columns 未指定または空配列なら全カラム返す。
 */
export async function getUserColumns(
  projectKey: string,
  userId: string,
  columns?: string[],
): Promise<Record<string, unknown>> {
  const { tableName, schemaColumns } = await loadProjectStorage(projectKey);

  const targetCols = (columns && columns.length > 0)
    ? columns.filter((c) => c in schemaColumns && !schemaColumns[c]._deleted)
    : Object.keys(schemaColumns).filter((c) => !schemaColumns[c]._deleted);

  for (const c of targetCols) assertSafeColumn(c);

  if (targetCols.length === 0) return {};

  // opt-out (同意で外した推奨 user_data.module:<m> を含む) 中の module の列は値を渡さない。
  // opt-out 時に NULL 化済みだが、その後に書かれた値があっても読ませない。
  const optedOutModules = new Set<string>();
  for (const module of new Set(targetCols.map((c) => schemaColumns[c].module).filter((m): m is string => !!m))) {
    if (await isOptedOut(userId, projectKey, module)) optedOutModules.add(module);
  }
  const masked = (c: string) => optedOutModules.has(schemaColumns[c].module ?? "");

  const { default: postgres } = await import("postgres");
  const sqlClient = postgres(config.databaseUrl, { max: 1 });
  try {
    const selectCols = targetCols.map((c) => `"${c}"`).join(", ");
    const rows = await sqlClient.unsafe(
      `SELECT ${selectCols} FROM "${tableName}" WHERE user_id = $1 LIMIT 1`,
      [userId],
    );
    if (rows.length === 0) {
      // レコードなしなら全て null
      const empty: Record<string, unknown> = {};
      for (const c of targetCols) empty[c] = null;
      return empty;
    }
    const result: Record<string, unknown> = {};
    for (const c of targetCols) result[c] = masked(c) ? null : rows[0][c] ?? null;
    return result;
  } catch (err) {
    console.warn(`[project-data] getUserColumns failed (${projectKey}):`, err);
    const empty: Record<string, unknown> = {};
    for (const c of targetCols) empty[c] = null;
    return empty;
  } finally {
    await sqlClient.end();
  }
}

/**
 * プロジェクトクライアント向け: 部分 upsert。
 * オプトアウト中のモジュールに属するカラムは書き込み拒否 (エラー)。
 */
export async function setUserData(
  projectKey: string,
  userId: string,
  data: Record<string, unknown>,
): Promise<{ ok: true; updated: string[] }> {
  const { tableName, schemaColumns } = await loadProjectStorage(projectKey);

  const targetCols = Object.keys(data).filter(
    (c) => c in schemaColumns && !schemaColumns[c]._deleted,
  );
  if (targetCols.length === 0) {
    throw AppError.badRequest("No valid columns to update");
  }

  // オプトアウトチェック: 各カラムの module が opt-out されていないか
  for (const c of targetCols) {
    const mod = schemaColumns[c].module;
    if (!mod) continue;
    if (await isOptedOut(userId, projectKey, mod)) {
      throw AppError.badRequest(
        `User has opted out of module "${mod}" for project "${projectKey}"`,
      );
    }
  }

  for (const c of targetCols) assertSafeColumn(c);

  const { default: postgres } = await import("postgres");
  const sqlClient = postgres(config.databaseUrl, { max: 1 });
  try {
    // INSERT ... ON CONFLICT DO UPDATE (upsert)
    const colList = ["user_id", ...targetCols].map((c) => `"${c}"`).join(", ");
    const placeholders = ["$1", ...targetCols.map((_, i) => `$${i + 2}`)].join(", ");
    const updateClause = targetCols
      .map((c) => `"${c}" = EXCLUDED."${c}"`)
      .concat([`updated_at = NOW()`])
      .join(", ");
    const values = [userId, ...targetCols.map((c) =>
      toUserDataParameter(sqlClient, data[c], schemaColumns[c].type)
    )];
    await sqlClient.unsafe(
      `INSERT INTO "${tableName}" (${colList}, created_at, updated_at)
       VALUES (${placeholders}, NOW(), NOW())
       ON CONFLICT (user_id) DO UPDATE SET ${updateClause}`,
      values as never[],
    );
    await cache.invalidate(userId, projectKey);
    return { ok: true, updated: targetCols };
  } finally {
    await sqlClient.end();
  }
}

/** プロジェクトクライアント向け: 指定カラムを NULL にする (opt-out とは別) */
export async function deleteUserColumns(
  projectKey: string,
  userId: string,
  columns: string[],
): Promise<{ ok: true; deleted: string[] }> {
  const { tableName, schemaColumns } = await loadProjectStorage(projectKey);
  const targetCols = columns.filter(
    (c) => c in schemaColumns && !schemaColumns[c]._deleted,
  );
  if (targetCols.length === 0) return { ok: true, deleted: [] };

  for (const c of targetCols) assertSafeColumn(c);

  const { default: postgres } = await import("postgres");
  const sqlClient = postgres(config.databaseUrl, { max: 1 });
  try {
    const setClauses = targetCols.map((c) => `"${c}" = NULL`);
    setClauses.push(`updated_at = NOW()`);
    await sqlClient.unsafe(
      `UPDATE "${tableName}" SET ${setClauses.join(", ")} WHERE user_id = $1`,
      [userId],
    );
    await cache.invalidate(userId, projectKey);
    return { ok: true, deleted: targetCols };
  } finally {
    await sqlClient.end();
  }
}

/** ユーザーがオプトアウト中のモジュールか判定 */
export async function isOptedOut(userId: string, projectKey: string, moduleKey: string): Promise<boolean> {
  const rows = await db.select({ userId: dbSchema.userDataOptouts.userId })
    .from(dbSchema.userDataOptouts)
    .where(and(
      eq(dbSchema.userDataOptouts.userId, userId),
      eq(dbSchema.userDataOptouts.serviceId, projectKey),
      eq(dbSchema.userDataOptouts.categoryKey, `module:${moduleKey}`),
    )).limit(1);
  return rows.length > 0;
}

// ═══ OAuth Token Storage (project-owned) ══════════════════════════════
// 各プロジェクトは OAuth トークンを自前で保管せず Cernere に預ける。
// personal data rule (Schedula CLAUDE.md §個人データ保管禁止) の準拠基盤。

export interface OAuthTokenInput {
  provider: string;
  accessToken?: string | null;
  refreshToken?: string | null;
  expiresAt?: string | null;  // ISO 8601
  tokenType?: string | null;
  scope?: string | null;
  metadata?: Record<string, unknown>;
}

export interface OAuthTokenRecord {
  provider: string;
  accessToken: string | null;
  refreshToken: string | null;
  expiresAt: string | null;
  tokenType: string | null;
  scope: string | null;
  metadata: Record<string, unknown>;
  createdAt: string;
  updatedAt: string;
}

export async function storeOAuthToken(
  projectKey: string,
  userId: string,
  input: OAuthTokenInput,
): Promise<{ ok: true; provider: string }> {
  if (!input.provider) throw AppError.badRequest("provider is required");

  const expiresAt = input.expiresAt ? new Date(input.expiresAt) : null;
  const now = new Date();

  const existing = await db.select()
    .from(dbSchema.projectOauthTokens)
    .where(and(
      eq(dbSchema.projectOauthTokens.projectKey, projectKey),
      eq(dbSchema.projectOauthTokens.userId, userId),
      eq(dbSchema.projectOauthTokens.provider, input.provider),
    )).limit(1);

  if (existing.length > 0) {
    await db.update(dbSchema.projectOauthTokens)
      .set({
        // 新しい平文が来たときだけ暗号化して上書き。来なければ保存済み (暗号化済 or
        // 移行前平文) の値をそのまま保持する — 既存値を二重暗号化しない。
        accessToken: input.accessToken != null
          ? encryptToken(input.accessToken)
          : existing[0].accessToken,
        refreshToken: input.refreshToken != null
          ? encryptToken(input.refreshToken)
          : existing[0].refreshToken,
        expiresAt: expiresAt ?? existing[0].expiresAt,
        tokenType: input.tokenType ?? existing[0].tokenType,
        scope: input.scope ?? existing[0].scope,
        metadata: input.metadata ?? (existing[0].metadata as Record<string, unknown>),
        updatedAt: now,
      })
      .where(eq(dbSchema.projectOauthTokens.id, existing[0].id));
  } else {
    await db.insert(dbSchema.projectOauthTokens).values({
      projectKey,
      userId,
      provider: input.provider,
      accessToken: encryptToken(input.accessToken),
      refreshToken: encryptToken(input.refreshToken),
      expiresAt,
      tokenType: input.tokenType ?? null,
      scope: input.scope ?? null,
      metadata: (input.metadata ?? {}) as Record<string, unknown>,
      createdAt: now,
      updatedAt: now,
    });
  }

  return { ok: true, provider: input.provider };
}

export async function getOAuthToken(
  projectKey: string,
  userId: string,
  provider: string,
): Promise<OAuthTokenRecord | null> {
  if (!provider) throw AppError.badRequest("provider is required");

  const rows = await db.select()
    .from(dbSchema.projectOauthTokens)
    .where(and(
      eq(dbSchema.projectOauthTokens.projectKey, projectKey),
      eq(dbSchema.projectOauthTokens.userId, userId),
      eq(dbSchema.projectOauthTokens.provider, provider),
    )).limit(1);

  if (rows.length === 0) return null;
  const r = rows[0];
  return {
    provider: r.provider,
    accessToken: decryptToken(r.accessToken),
    refreshToken: decryptToken(r.refreshToken),
    expiresAt: r.expiresAt ? r.expiresAt.toISOString() : null,
    tokenType: r.tokenType,
    scope: r.scope,
    metadata: (r.metadata ?? {}) as Record<string, unknown>,
    createdAt: r.createdAt.toISOString(),
    updatedAt: r.updatedAt.toISOString(),
  };
}

export async function listOAuthTokens(
  projectKey: string,
  userId: string,
): Promise<OAuthTokenRecord[]> {
  const rows = await db.select()
    .from(dbSchema.projectOauthTokens)
    .where(and(
      eq(dbSchema.projectOauthTokens.projectKey, projectKey),
      eq(dbSchema.projectOauthTokens.userId, userId),
    ));

  return rows.map((r) => ({
    provider: r.provider,
    accessToken: decryptToken(r.accessToken),
    refreshToken: decryptToken(r.refreshToken),
    expiresAt: r.expiresAt ? r.expiresAt.toISOString() : null,
    tokenType: r.tokenType,
    scope: r.scope,
    metadata: (r.metadata ?? {}) as Record<string, unknown>,
    createdAt: r.createdAt.toISOString(),
    updatedAt: r.updatedAt.toISOString(),
  }));
}

export async function deleteOAuthToken(
  projectKey: string,
  userId: string,
  provider: string,
): Promise<{ ok: true; deleted: boolean }> {
  if (!provider) throw AppError.badRequest("provider is required");

  await db.delete(dbSchema.projectOauthTokens)
    .where(and(
      eq(dbSchema.projectOauthTokens.projectKey, projectKey),
      eq(dbSchema.projectOauthTokens.userId, userId),
      eq(dbSchema.projectOauthTokens.provider, provider),
    ));

  return { ok: true, deleted: true };
}

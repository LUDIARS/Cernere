/**
 * マイグレーション自動実行
 *
 * migrations/ ディレクトリの SQL ファイルを番号順に実行する。
 * 適用済みのマイグレーションは _migrations テーブルで管理し、スキップする。
 *
 * Rust (sqlx) からの移行:
 *   _sqlx_migrations テーブルが存在する場合、適用済みバージョンを
 *   _migrations にコピーして既存 SQL の再実行を防ぐ。
 */

import fs from "node:fs";
import path from "node:path";
import postgres from "postgres";
import { config } from "../config.js";
import {
  isIgnorableMigrationError,
  listMigrationFiles,
  renamedMigrationsIn,
  resolveMigrationsDir,
  skippedMigrationsFromEnv,
  splitStatements,
} from "./migration-files.js";

export async function runMigrations(): Promise<void> {
  const sql = postgres(config.databaseUrl, { max: 1 });

  try {
    // マイグレーション管理テーブルを作成
    await sql`
      CREATE TABLE IF NOT EXISTS _migrations (
        version TEXT PRIMARY KEY,
        applied_at TIMESTAMPTZ NOT NULL DEFAULT now()
      )
    `;

    // Rust (sqlx) からの移行: _sqlx_migrations があれば適用済みをコピー
    await importFromSqlx(sql);

    const migrationsDir = resolveMigrationsDir();

    if (!fs.existsSync(migrationsDir)) {
      console.log(`[migrate] Migrations directory not found: ${migrationsDir}`);
      console.log("[migrate] Skipping migrations");
      return;
    }

    // 番号の重複を解くために改名した migration は、適用済みの記録も新しい version へ移す (流し直さない)。
    await renameAppliedMigrations(sql, renamedMigrationsIn(migrationsDir));

    // 適用済みバージョンを取得
    const applied = await sql<{ version: string }[]>`
      SELECT version FROM _migrations ORDER BY version
    `;
    const appliedSet = new Set(applied.map((r) => r.version));

    const files = listMigrationFiles(migrationsDir);
    // 利用先の登録状態を前提にする migration は CERNERE_MIGRATIONS_SKIP で飛ばせる (記録しない)。
    const skipped = skippedMigrationsFromEnv(migrationsDir);

    let appliedCount = 0;
    for (const file of files) {
      const version = file.replace(".sql", "");
      if (appliedSet.has(version)) {
        continue;
      }
      if (skipped.has(version)) {
        console.log(`[migrate] Skipped by CERNERE_MIGRATIONS_SKIP: ${file}`);
        continue;
      }

      const filePath = path.join(migrationsDir, file);
      const sqlContent = fs.readFileSync(filePath, "utf-8");

      console.log(`[migrate] Applying: ${file}`);
      try {
        // 各ステートメントを個別実行（エラー耐性のため）
        const statements = splitStatements(sqlContent);
        for (const stmt of statements) {
          try {
            await sql.unsafe(stmt);
          } catch (err) {
            const code = (err as { code?: string }).code;
            // 「既に存在する」系のエラーはスキップして続行 (冪等運用)
            if (isIgnorableMigrationError(code)) {
              console.log(`[migrate]   Skipped (${code}): ${stmt.slice(0, 80)}...`);
              continue;
            }
            throw err;
          }
        }
        await sql`INSERT INTO _migrations (version) VALUES (${version})`;
        appliedCount++;
      } catch (err) {
        console.error(`[migrate] Failed to apply ${file}:`, (err as Error).message);
        throw err;
      }
    }

    if (appliedCount > 0) {
      console.log(`[migrate] Applied ${appliedCount} migration(s)`);
    } else {
      const note = skipped.size > 0 ? ` (${skipped.size} skipped by CERNERE_MIGRATIONS_SKIP)` : "";
      console.log(`[migrate] All ${files.length - skipped.size} migrations already applied${note}`);
    }
  } finally {
    await sql.end();
  }
}

/**
 * renamed-migrations.json の旧 version の記録を新 version へ書き換える。
 * 新 version の記録が既にあれば旧 version の記録を消すだけにする (何度流しても同じ結果)。
 */
async function renameAppliedMigrations(sql: postgres.Sql, renames: ReadonlyArray<[string, string]>): Promise<void> {
  for (const [from, to] of renames) {
    const moved = await sql.begin(async (tx) => {
      const old = await tx`DELETE FROM _migrations WHERE version = ${from} RETURNING applied_at`;
      if (old.length === 0) return false;
      await tx`INSERT INTO _migrations (version, applied_at) VALUES (${to}, ${old[0].applied_at}) ON CONFLICT (version) DO NOTHING`;
      return true;
    });
    if (moved) console.log(`[migrate] Renamed applied migration: ${from} -> ${to}`);
  }
}

/**
 * _sqlx_migrations テーブルから既存の適用済みバージョンをインポート
 */
async function importFromSqlx(sql: postgres.Sql): Promise<void> {
  try {
    const exists = await sql`
      SELECT EXISTS (
        SELECT 1 FROM information_schema.tables
        WHERE table_schema = 'public' AND table_name = '_sqlx_migrations'
      ) AS exists
    `;

    if (!exists[0]?.exists) return;

    // _sqlx_migrations からバージョンを取得 (version は bigint)
    const sqlxMigrations = await sql<{ version: string; description: string }[]>`
      SELECT version::text, description FROM _sqlx_migrations ORDER BY version
    `;

    if (sqlxMigrations.length === 0) return;

    // 既に _migrations にあるものを除外
    const existing = await sql<{ version: string }[]>`
      SELECT version FROM _migrations
    `;
    const existingSet = new Set(existing.map((r) => r.version));

    // sqlx のバージョン番号 (例: 1, 2, 3) をファイル名ベース (例: 001_initial) にマッピング
    // description からファイル名を推測
    let imported = 0;
    for (const m of sqlxMigrations) {
      // description は通常 "initial", "google auth and password" のような形式
      // version番号からファイルプレフィックスを生成
      const prefix = m.version.padStart(3, "0");
      const version = `${prefix}_${m.description.replace(/\s+/g, "_").toLowerCase()}`;

      if (existingSet.has(version)) continue;

      await sql`INSERT INTO _migrations (version) VALUES (${version}) ON CONFLICT DO NOTHING`;
      imported++;
    }

    if (imported > 0) {
      console.log(`[migrate] Imported ${imported} version(s) from _sqlx_migrations`);
    }
  } catch {
    // _sqlx_migrations が存在しない場合やエラーは無視
  }
}

/**
 * migration ファイルの探索・ステートメント分割・冪等スキップ判定。
 *
 * runMigrations (起動時適用) と migration dry-run (配備前確認) が同じ規則で
 * SQL を解釈するよう、 ここを唯一の実装にする。
 */

import fs from "node:fs";
import path from "node:path";

/**
 * 「既に存在する」系のエラーはスキップして続行する (冪等運用)。
 * 42P01 (relation does not exist) 等、構造不整合のエラーはスキップしない
 *   — テーブル未作成を隠蔽するとデータ破損の原因になるため。
 */
const IGNORABLE_CODES = new Set([
  "42P07",  // duplicate_table (relation already exists)
  "42701",  // duplicate_column
  "42710",  // duplicate_object (index, type, etc.)
  "42P06",  // duplicate_schema
  "42P04",  // duplicate_database
  "23505",  // unique_violation (duplicate key)
  "42P16",  // invalid_table_definition (PK すでにある等、冪等ケース)
]);

export function isIgnorableMigrationError(code: string | undefined): boolean {
  return code !== undefined && IGNORABLE_CODES.has(code);
}

/** migrations/ ディレクトリを探す (見つからなければ第一候補を返す)。 */
export function resolveMigrationsDir(cwd: string = process.cwd()): string {
  const candidates = [
    path.resolve(cwd, "..", "migrations"),
    path.resolve("/app", "migrations"),
    path.resolve(cwd, "migrations"),
  ];
  return candidates.find((d) => fs.existsSync(d)) ?? candidates[0];
}

/** SQL ファイルを番号順に返す。 */
export function listMigrationFiles(migrationsDir: string): string[] {
  return fs.readdirSync(migrationsDir).filter((f) => f.endsWith(".sql")).sort();
}

export function migrationVersion(file: string): string {
  return file.replace(".sql", "");
}

/** 番号の重複を解くために改名した migration (旧 version → 新 version) を書いたファイル (migrations/ に置く)。 */
export const RENAMED_MIGRATIONS_FILE = "renamed-migrations.json";

/** renamed-migrations.json → 旧 version と新 version の組。形が崩れていれば例外。 */
export function parseRenamedMigrations(manifest: string | undefined): Array<[string, string]> {
  if (manifest === undefined) return [];
  const parsed = JSON.parse(manifest) as { renames?: unknown };
  const renames = parsed.renames ?? {};
  if (typeof renames !== "object" || renames === null || Array.isArray(renames)) {
    throw new Error(`${RENAMED_MIGRATIONS_FILE}: "renames" must be an object`);
  }
  const pairs: Array<[string, string]> = [];
  for (const [from, to] of Object.entries(renames as Record<string, unknown>)) {
    if (typeof to !== "string" || to === "" || to === from) {
      throw new Error(`${RENAMED_MIGRATIONS_FILE}: "${from}" must map to another version`);
    }
    pairs.push([from, to]);
  }
  return pairs;
}

/** migrations ディレクトリの renamed-migrations.json を読む (無ければ空)。 */
export function renamedMigrationsIn(migrationsDir: string): Array<[string, string]> {
  const manifestPath = path.join(migrationsDir, RENAMED_MIGRATIONS_FILE);
  return parseRenamedMigrations(fs.existsSync(manifestPath) ? fs.readFileSync(manifestPath, "utf-8") : undefined);
}

/** 適用済みの version の集合に改名を当てる (dry-run 用。DB は書き換えない)。 */
export function applyRenames(applied: ReadonlySet<string>, renames: ReadonlyArray<[string, string]>): Set<string> {
  const result = new Set(applied);
  for (const [from, to] of renames) {
    if (result.has(from)) {
      result.delete(from);
      result.add(to);
    }
  }
  return result;
}

/** 利用先の登録状態を前提にする migration のまとまりを書いたファイル (migrations/ に置く)。 */
export const CONSUMER_MIGRATIONS_FILE = "consumer-migrations.json";

/**
 * CERNERE_MIGRATIONS_SKIP (カンマ区切り) → 適用しない migration の version の集合。
 * 各要素は consumer-migrations.json のまとまりの名前 (例: glab) か、version そのもの。
 * 綴りの誤りで黙って何も飛ばさないよう、知らない名前・存在しない version は例外にする。
 */
export function resolveSkippedMigrations(
  raw: string | undefined,
  knownVersions: readonly string[],
  consumerManifest: string | undefined,
): Set<string> {
  const skipped = new Set<string>();
  const entries = (raw ?? "").split(",").map((e) => e.trim()).filter((e) => e.length > 0);
  if (entries.length === 0) return skipped;
  const known = new Set(knownVersions);
  let groups: Record<string, unknown> = {};
  if (consumerManifest !== undefined) {
    const parsed = JSON.parse(consumerManifest) as { groups?: unknown };
    if (parsed.groups !== undefined && (typeof parsed.groups !== "object" || parsed.groups === null || Array.isArray(parsed.groups))) {
      throw new Error(`${CONSUMER_MIGRATIONS_FILE}: "groups" must be an object`);
    }
    groups = (parsed.groups ?? {}) as Record<string, unknown>;
  }
  for (const entry of entries) {
    const versions = Object.prototype.hasOwnProperty.call(groups, entry) ? groups[entry] : [entry];
    if (!Array.isArray(versions) || versions.some((v) => typeof v !== "string")) {
      throw new Error(`${CONSUMER_MIGRATIONS_FILE}: group "${entry}" must be a list of versions`);
    }
    for (const version of versions as string[]) {
      if (!known.has(version)) throw new Error(`CERNERE_MIGRATIONS_SKIP: unknown migration or group "${version}"`);
      skipped.add(version);
    }
  }
  return skipped;
}

/** migrations ディレクトリと環境変数から、適用しない version の集合を作る。 */
export function skippedMigrationsFromEnv(migrationsDir: string, raw: string | undefined = process.env.CERNERE_MIGRATIONS_SKIP): Set<string> {
  if (!raw || raw.trim() === "") return new Set();
  const manifestPath = path.join(migrationsDir, CONSUMER_MIGRATIONS_FILE);
  const manifest = fs.existsSync(manifestPath) ? fs.readFileSync(manifestPath, "utf-8") : undefined;
  return resolveSkippedMigrations(raw, listMigrationFiles(migrationsDir).map(migrationVersion), manifest);
}

/**
 * SQL テキストをステートメントに分割。
 *
 * 単純な `;` split だと、文字列リテラルやコメント中に `;` が含まれた
 * (e.g. JSON の description) 際にステートメントが途中で切れてしまう。
 * PostgreSQL の字句に従い以下を文字列とみなしてスキップする:
 *   - 単一引用符 `'...'` (`''` で escape)
 *   - dollar-quote `$tag$...$tag$`
 *   - 行コメント `-- ... \n`
 *   - ブロックコメント `/* ... *​/` (ネスト対応)
 * 二重引用符 `"..."` は識別子なので `;` を含めることは無いが、
 * 一応文字列同様に扱う。
 */
export function splitStatements(sqlText: string): string[] {
  const out: string[] = [];
  let buf = "";
  let i = 0;
  const n = sqlText.length;

  while (i < n) {
    const c = sqlText[i];
    const next = sqlText[i + 1];

    // 行コメント
    if (c === "-" && next === "-") {
      const eol = sqlText.indexOf("\n", i);
      const end = eol === -1 ? n : eol + 1;
      buf += sqlText.slice(i, end);
      i = end;
      continue;
    }

    // ブロックコメント (ネスト対応)
    if (c === "/" && next === "*") {
      let depth = 1;
      let j = i + 2;
      while (j < n && depth > 0) {
        if (sqlText[j] === "/" && sqlText[j + 1] === "*") {
          depth++;
          j += 2;
        } else if (sqlText[j] === "*" && sqlText[j + 1] === "/") {
          depth--;
          j += 2;
        } else {
          j++;
        }
      }
      buf += sqlText.slice(i, j);
      i = j;
      continue;
    }

    // 単一引用符文字列 ('' は escape)
    if (c === "'") {
      let j = i + 1;
      while (j < n) {
        if (sqlText[j] === "'") {
          if (sqlText[j + 1] === "'") {
            j += 2;
            continue;
          }
          j++;
          break;
        }
        j++;
      }
      buf += sqlText.slice(i, j);
      i = j;
      continue;
    }

    // 二重引用符識別子 ("" は escape)
    if (c === '"') {
      let j = i + 1;
      while (j < n) {
        if (sqlText[j] === '"') {
          if (sqlText[j + 1] === '"') {
            j += 2;
            continue;
          }
          j++;
          break;
        }
        j++;
      }
      buf += sqlText.slice(i, j);
      i = j;
      continue;
    }

    // dollar-quote ($tag$ ... $tag$)
    if (c === "$") {
      const tagMatch = /^\$([A-Za-z_][A-Za-z0-9_]*)?\$/.exec(sqlText.slice(i));
      if (tagMatch) {
        const tag = tagMatch[0]; // 例: $$ or $foo$
        const start = i + tag.length;
        const close = sqlText.indexOf(tag, start);
        const end = close === -1 ? n : close + tag.length;
        buf += sqlText.slice(i, end);
        i = end;
        continue;
      }
    }

    if (c === ";") {
      out.push(buf);
      buf = "";
      i++;
      continue;
    }

    buf += c;
    i++;
  }

  if (buf.length > 0) out.push(buf);

  return out
    .map(stripLeadingComments)
    .filter((s) => s.length > 0);
}

/** ステートメント先頭の `-- コメント行` と空行を除去 */
function stripLeadingComments(raw: string): string {
  const lines = raw.split("\n");
  let i = 0;
  while (i < lines.length) {
    const trimmed = lines[i].trim();
    if (trimmed === "" || trimmed.startsWith("--")) {
      i++;
      continue;
    }
    break;
  }
  return lines.slice(i).join("\n").trim();
}

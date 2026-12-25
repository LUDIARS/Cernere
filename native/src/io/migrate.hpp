// Domain: persistence-migration
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 2. 内部の仕組みの棚卸し / 2.4 migration
#pragma once
// migration の自動適用 (server/src/db/migrate.ts の移植。規則は同じ: PORTING.md §2.4)。

#include <filesystem>
#include <functional>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/steps.hpp"
#include "io/pg.hpp"

namespace cr::io {

using MigrateLog = std::function<void(const std::string&)>;

struct MigrateResult {
	std::size_t total_files = 0;
	std::size_t applied = 0;
	std::size_t imported_from_sqlx = 0;
	std::size_t skipped_migrations = 0;
	std::size_t renamed_records = 0;  // renamed-migrations.json で新しい version へ移した適用済みの記録  // CERNERE_MIGRATIONS_SKIP で飛ばした (記録しない) ファイル
	std::size_t remaining = 0;  // limit を超えたので、次の実行に残したファイル
	std::vector<std::string> skipped_statements;  // "<SQLSTATE>: <文の先頭 80 字>"
};

/** migrations ディレクトリの候補 (Node 版と同じ順: <cwd>/../migrations, /app/migrations, <cwd>/migrations)。 */
std::filesystem::path resolve_migrations_dir(const std::filesystem::path& cwd);
/** *.sql をファイル名順に (JS の sort と同じ UTF-16 順。ファイル名は ASCII なのでバイト順と一致)。 */
std::vector<std::string> list_migration_files(const std::filesystem::path& dir);

/** 番号の重複を解くために改名した migration (旧 version → 新 version) を書いたファイル (migrations/ に置く)。 */
inline constexpr const char* renamed_migrations_file = "renamed-migrations.json";

/** renamed-migrations.json → (旧, 新) の組 (migration-files.ts の parseRenamedMigrations と同じ)。形の崩れは std::runtime_error。 */
std::vector<std::pair<std::string, std::string>> parse_renamed_migrations(const std::optional<std::string>& manifest);
/** migrations ディレクトリの renamed-migrations.json を読む (無ければ空)。 */
std::vector<std::pair<std::string, std::string>> renamed_migrations_in(const std::filesystem::path& dir);

/** 利用先の登録状態を前提にする migration のまとまりを書いたファイル (migrations/ に置く)。 */
inline constexpr const char* consumer_migrations_file = "consumer-migrations.json";

/**
 * CERNERE_MIGRATIONS_SKIP (カンマ区切り) → 適用しない version の集合 (migration-files.ts の resolveSkippedMigrations と同じ)。
 * 各要素は consumer-migrations.json のまとまりの名前 (例: glab) か version そのもの。
 * 知らない名前・存在しない version・形の崩れた manifest は std::runtime_error (綴りの誤りで黙って適用しない)。
 */
std::set<std::string> resolve_skipped_migrations(std::string_view raw, const std::vector<std::string>& known_versions,
                                                 const std::optional<std::string>& consumer_manifest);
/** migrations ディレクトリの manifest とファイル一覧から resolve_skipped_migrations する。 */
std::set<std::string> skipped_migrations_from(const std::filesystem::path& dir, std::string_view raw);

/**
 * 適用する。ディレクトリが無ければ何もしない (Node 版と同じ)。失敗は DbError / std::runtime_error。
 * skip にある version は適用せず _migrations にも記録しない。
 * steps で段 (prepare と、apply の下の migration ごと) を知らせ、止めるように言われたら文と文の間でやめる (StepStopped)。
 * 1 回に適用するのは limit 件まで。
 * 適用の前に、renamed-migrations.json の旧 version の記録を新 version へ書き換える (流し直さない)。
 */
MigrateResult run_migrations(Database& db, const std::filesystem::path& dir, const MigrateLog& log,
                             const std::set<std::string>& skip = {}, core::Steps& steps = core::silent_steps(),
                             std::size_t limit = std::numeric_limits<std::size_t>::max());

/** まだ適用していない version (適用する順)。DB は読むだけ。飛ばす分は除き、改名した分は旧い記録も適用済みとして数える。 */
std::vector<std::string> pending_migrations(Database& db, const std::filesystem::path& dir, const std::set<std::string>& skip = {});

} // namespace cr::io

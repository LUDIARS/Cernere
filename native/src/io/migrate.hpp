#pragma once
// migration の自動適用 (server/src/db/migrate.ts の移植。規則は同じ: PORTING.md §2.4)。

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "io/pg.hpp"

namespace cr::io {

using MigrateLog = std::function<void(const std::string&)>;

struct MigrateResult {
	std::size_t total_files = 0;
	std::size_t applied = 0;
	std::size_t imported_from_sqlx = 0;
	std::vector<std::string> skipped_statements;  // "<SQLSTATE>: <文の先頭 80 字>"
};

/** migrations ディレクトリの候補 (Node 版と同じ順: <cwd>/../migrations, /app/migrations, <cwd>/migrations)。 */
std::filesystem::path resolve_migrations_dir(const std::filesystem::path& cwd);
/** *.sql をファイル名順に (JS の sort と同じ UTF-16 順。ファイル名は ASCII なのでバイト順と一致)。 */
std::vector<std::string> list_migration_files(const std::filesystem::path& dir);

/** 適用する。ディレクトリが無ければ何もしない (Node 版と同じ)。失敗は DbError / std::runtime_error。 */
MigrateResult run_migrations(Database& db, const std::filesystem::path& dir, const MigrateLog& log);

} // namespace cr::io

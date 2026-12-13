#include "io/migrate.hpp"

#include <algorithm>
#include <set>

#include "core/sql_split.hpp"
#include "lapilli/fs.hpp"
#include "lapilli/text.hpp"

namespace cr::io {

namespace fs = std::filesystem;

namespace {

// 1 ファイルの上限 (最大の既存 migration は数十 KiB)。
constexpr std::size_t max_migration_bytes = 4 * 1024 * 1024;

std::string head80(const std::string& stmt) {
	// JS の slice(0, 80) は UTF-16 単位。
	return lapilli::text::js_slice(stmt, 0, 80);
}

std::size_t import_from_sqlx(Database& db) {
	try {
		const auto exists = db.query(
		    "SELECT EXISTS (SELECT 1 FROM information_schema.tables WHERE table_schema = 'public' AND table_name = "
		    "'_sqlx_migrations') AS exists");
		if (exists.empty() || exists.at(0, "exists") != std::optional<std::string>("t")) return 0;
		const auto sqlx = db.query("SELECT version::text AS version, description FROM _sqlx_migrations ORDER BY version");
		if (sqlx.empty()) return 0;
		std::set<std::string> existing;
		const auto rows = db.query("SELECT version FROM _migrations");
		for (std::size_t i = 0; i < rows.size(); ++i) existing.insert(rows.at(i, "version").value_or(""));
		std::size_t imported = 0;
		for (std::size_t i = 0; i < sqlx.size(); ++i) {
			std::string prefix = sqlx.at(i, "version").value_or("");
			while (prefix.size() < 3) prefix.insert(prefix.begin(), '0');
			// description.replace(/\s+/g, "_").toLowerCase()
			std::string desc;
			bool in_space = false;
			for (const char c : sqlx.at(i, "description").value_or("")) {
				const bool space = c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
				if (space) {
					if (!in_space) desc += '_';
					in_space = true;
				} else {
					desc += c;
					in_space = false;
				}
			}
			const std::string version = prefix + "_" + lapilli::text::ascii_lower(desc);
			if (existing.count(version) != 0) continue;
			db.query("INSERT INTO _migrations (version) VALUES ($1) ON CONFLICT DO NOTHING", {version});
			++imported;
		}
		return imported;
	} catch (const DbError&) {
		// _sqlx_migrations の読み取りの失敗は無視する (Node 版と同じ)。
		return 0;
	}
}

} // namespace

fs::path resolve_migrations_dir(const fs::path& cwd) {
	const std::vector<fs::path> candidates = {(cwd / ".." / "migrations").lexically_normal(), fs::path("/app/migrations"),
	                                          (cwd / "migrations").lexically_normal()};
	for (const auto& c : candidates) {
		std::error_code ec;
		if (fs::exists(c, ec)) return c;
	}
	return candidates.front();
}

std::vector<std::string> list_migration_files(const fs::path& dir) {
	std::vector<std::string> files;
	for (const auto& entry : fs::directory_iterator(dir)) {
		const std::string name = entry.path().filename().string();
		if (name.size() >= 4 && name.compare(name.size() - 4, 4, ".sql") == 0) files.push_back(name);
	}
	std::sort(files.begin(), files.end());
	return files;
}

MigrateResult run_migrations(Database& db, const fs::path& dir, const MigrateLog& log) {
	MigrateResult result;
	db.query("CREATE TABLE IF NOT EXISTS _migrations (version TEXT PRIMARY KEY, applied_at TIMESTAMPTZ NOT NULL DEFAULT now())");
	result.imported_from_sqlx = import_from_sqlx(db);
	if (result.imported_from_sqlx > 0) log("[migrate] Imported " + std::to_string(result.imported_from_sqlx) + " version(s) from _sqlx_migrations");

	std::set<std::string> applied;
	const auto rows = db.query("SELECT version FROM _migrations ORDER BY version");
	for (std::size_t i = 0; i < rows.size(); ++i) applied.insert(rows.at(i, "version").value_or(""));

	std::error_code ec;
	if (!fs::exists(dir, ec)) {
		log("[migrate] Migrations directory not found: " + dir.string());
		log("[migrate] Skipping migrations");
		return result;
	}
	const auto files = list_migration_files(dir);
	result.total_files = files.size();
	for (const auto& file : files) {
		const std::string version = core::sql::migration_version(file);
		if (applied.count(version) != 0) continue;
		const auto text = lapilli::fs::read_file_or_throw(dir / file, max_migration_bytes);
		log("[migrate] Applying: " + file);
		for (const auto& stmt : core::sql::split_statements(text)) {
			try {
				db.query(stmt);
			} catch (const DbError& e) {
				if (core::sql::is_ignorable_migration_error(e.sqlstate())) {
					const std::string note = e.sqlstate() + ": " + head80(stmt);
					log("[migrate]   Skipped (" + e.sqlstate() + "): " + head80(stmt) + "...");
					result.skipped_statements.push_back(note);
					continue;
				}
				log("[migrate] Failed to apply " + file + ": " + e.what());
				throw;
			}
		}
		db.query("INSERT INTO _migrations (version) VALUES ($1)", {version});
		++result.applied;
	}
	if (result.applied > 0) {
		log("[migrate] Applied " + std::to_string(result.applied) + " migration(s)");
	} else {
		log("[migrate] All " + std::to_string(files.size()) + " migrations already applied");
	}
	return result;
}

} // namespace cr::io

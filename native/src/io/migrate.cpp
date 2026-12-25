// Domain: persistence-migration
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 2. 内部の仕組みの棚卸し / 2.4 migration
#include "io/migrate.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "core/sql_split.hpp"
#include "lapilli/fs.hpp"
#include "lapilli/text.hpp"

namespace cr::io {

namespace fs = std::filesystem;

namespace {

// 1 ファイルの上限 (最大の既存 migration は数十 KiB)。
constexpr std::size_t max_migration_bytes = 4 * 1024 * 1024;
constexpr std::size_t max_manifest_bytes = 64 * 1024;

std::string trim(std::string_view s) {
	const auto first = s.find_first_not_of(" \t\r\n");
	if (first == std::string_view::npos) return {};
	const auto last = s.find_last_not_of(" \t\r\n");
	return std::string(s.substr(first, last - first + 1));
}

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
		const std::string name = lapilli::fs::to_utf8(entry.path().filename());
		if (name.size() >= 4 && name.compare(name.size() - 4, 4, ".sql") == 0) files.push_back(name);
	}
	std::sort(files.begin(), files.end());
	return files;
}

std::vector<std::pair<std::string, std::string>> parse_renamed_migrations(const std::optional<std::string>& manifest) {
	std::vector<std::pair<std::string, std::string>> pairs;
	if (!manifest) return pairs;
	nlohmann::json parsed;
	try {
		parsed = nlohmann::json::parse(*manifest);
	} catch (const nlohmann::json::exception&) {
		throw std::runtime_error(std::string(renamed_migrations_file) + ": invalid JSON");
	}
	if (!parsed.is_object()) throw std::runtime_error(std::string(renamed_migrations_file) + ": must be an object");
	if (!parsed.contains("renames")) return pairs;
	const auto& renames = parsed["renames"];
	if (!renames.is_object()) throw std::runtime_error(std::string(renamed_migrations_file) + ": \"renames\" must be an object");
	for (const auto& [from, to] : renames.items()) {
		if (!to.is_string() || to.get<std::string>().empty() || to.get<std::string>() == from) {
			throw std::runtime_error(std::string(renamed_migrations_file) + ": \"" + from + "\" must map to another version");
		}
		pairs.emplace_back(from, to.get<std::string>());
	}
	return pairs;
}

std::vector<std::pair<std::string, std::string>> renamed_migrations_in(const fs::path& dir) {
	std::error_code ec;
	if (!fs::exists(dir / renamed_migrations_file, ec)) return {};
	return parse_renamed_migrations(lapilli::fs::read_file_or_throw(dir / renamed_migrations_file, max_manifest_bytes));
}

std::set<std::string> resolve_skipped_migrations(std::string_view raw, const std::vector<std::string>& known_versions,
                                                 const std::optional<std::string>& consumer_manifest) {
	std::set<std::string> skipped;
	std::vector<std::string> entries;
	std::size_t start = 0;
	while (start <= raw.size()) {
		const auto comma = raw.find(',', start);
		const auto end = comma == std::string_view::npos ? raw.size() : comma;
		auto entry = trim(raw.substr(start, end - start));
		if (!entry.empty()) entries.push_back(std::move(entry));
		if (comma == std::string_view::npos) break;
		start = comma + 1;
	}
	if (entries.empty()) return skipped;
	const std::set<std::string> known(known_versions.begin(), known_versions.end());
	nlohmann::json groups = nlohmann::json::object();
	if (consumer_manifest) {
		nlohmann::json parsed;
		try {
			parsed = nlohmann::json::parse(*consumer_manifest);
		} catch (const nlohmann::json::exception&) {
			throw std::runtime_error(std::string(consumer_migrations_file) + ": invalid JSON");
		}
		if (!parsed.is_object()) throw std::runtime_error(std::string(consumer_migrations_file) + ": must be an object");
		if (parsed.contains("groups")) {
			if (!parsed["groups"].is_object()) throw std::runtime_error(std::string(consumer_migrations_file) + ": \"groups\" must be an object");
			groups = parsed["groups"];
		}
	}
	for (const auto& entry : entries) {
		std::vector<std::string> versions;
		if (groups.contains(entry)) {
			const auto& list = groups[entry];
			if (!list.is_array()) throw std::runtime_error(std::string(consumer_migrations_file) + ": group \"" + entry + "\" must be a list of versions");
			for (const auto& v : list) {
				if (!v.is_string()) throw std::runtime_error(std::string(consumer_migrations_file) + ": group \"" + entry + "\" must be a list of versions");
				versions.push_back(v.get<std::string>());
			}
		} else {
			versions.push_back(entry);
		}
		for (const auto& version : versions) {
			if (known.count(version) == 0) throw std::runtime_error("CERNERE_MIGRATIONS_SKIP: unknown migration or group \"" + version + "\"");
			skipped.insert(version);
		}
	}
	return skipped;
}

std::set<std::string> skipped_migrations_from(const fs::path& dir, std::string_view raw) {
	if (trim(raw).empty()) return {};
	std::vector<std::string> versions;
	for (const auto& file : list_migration_files(dir)) versions.push_back(core::sql::migration_version(file));
	std::optional<std::string> manifest;
	std::error_code ec;
	if (fs::exists(dir / consumer_migrations_file, ec)) manifest = lapilli::fs::read_file_or_throw(dir / consumer_migrations_file, max_manifest_bytes);
	return resolve_skipped_migrations(raw, versions, manifest);
}

namespace {

struct PendingFile {
	std::string file, version;
};

/** 適用済みの記録を整え、まだ適用していないファイルを順に返す。 */
std::vector<PendingFile> prepare_migrations(Database& db, const fs::path& dir, const MigrateLog& log, const std::set<std::string>& skip, MigrateResult& result) {
	db.query("CREATE TABLE IF NOT EXISTS _migrations (version TEXT PRIMARY KEY, applied_at TIMESTAMPTZ NOT NULL DEFAULT now())");
	result.imported_from_sqlx = import_from_sqlx(db);
	if (result.imported_from_sqlx > 0) log("[migrate] Imported " + std::to_string(result.imported_from_sqlx) + " version(s) from _sqlx_migrations");
	if (std::error_code ec; !fs::exists(dir, ec)) return {};
	// 番号の重複を解くために改名した migration は、適用済みの記録も新しい version へ移す (何度流しても同じ結果)。
	for (const auto& [from, to] : renamed_migrations_in(dir)) {
		bool moved = false;
		db.transaction([&](Database& tx) {
			const auto old = tx.query("DELETE FROM _migrations WHERE version = $1 RETURNING applied_at::text AS applied_at", {from});
			if (old.empty()) return;
			tx.query("INSERT INTO _migrations (version, applied_at) VALUES ($1, $2::timestamptz) ON CONFLICT (version) DO NOTHING",
			         {to, old.at(0, "applied_at")});
			moved = true;
		});
		if (moved) {
			log("[migrate] Renamed applied migration: " + from + " -> " + to);
			++result.renamed_records;
		}
	}

	std::set<std::string> applied;
	const auto rows = db.query("SELECT version FROM _migrations ORDER BY version");
	for (std::size_t i = 0; i < rows.size(); ++i) applied.insert(rows.at(i, "version").value_or(""));
	std::vector<PendingFile> pending;
	const auto files = list_migration_files(dir);
	result.total_files = files.size();
	for (const auto& file : files) {
		auto version = core::sql::migration_version(file);
		if (applied.contains(version)) continue;
		if (skip.contains(version)) {
			log("[migrate] Skipped by CERNERE_MIGRATIONS_SKIP: " + file);
			++result.skipped_migrations;
			continue;
		}
		pending.push_back({file, std::move(version)});
	}
	return pending;
}

/** 1 つのファイルを適用して記録する。飛ばした文の数を返す。 */
std::size_t apply_migration(Database& db, const fs::path& dir, const PendingFile& next, const MigrateLog& log, const core::Steps& steps, MigrateResult& result) {
	const auto skipped_before = result.skipped_statements.size();
	const auto text = lapilli::fs::read_file_or_throw(dir / next.file, max_migration_bytes);
	log("[migrate] Applying: " + next.file);
	for (const auto& stmt : core::sql::split_statements(text)) {
		if (steps.stopping()) throw core::StepStopped();
		try {
			db.query(stmt);
		} catch (const DbError& e) {
			if (core::sql::is_ignorable_migration_error(e.sqlstate())) {
				const std::string note = e.sqlstate() + ": " + head80(stmt);
				log("[migrate]   Skipped (" + e.sqlstate() + "): " + head80(stmt) + "...");
				result.skipped_statements.push_back(note);
				continue;
			}
			log("[migrate] Failed to apply " + next.file + ": " + e.what());
			throw;
		}
	}
	db.query("INSERT INTO _migrations (version) VALUES ($1)", {next.version});
	return result.skipped_statements.size() - skipped_before;
}

/** 名前の順に一つずつ適用する。途中で失敗しても、先に適用した分は残る。 */
void apply_migrations(Database& db, const fs::path& dir, const std::vector<PendingFile>& pending, const MigrateLog& log, core::Steps& steps, const std::string& parent, MigrateResult& result) {
	std::vector<std::string> units;
	for (const auto& next : pending) {
		units.push_back(steps.add(parent, {.name = "migration", .after = units.empty() ? std::string() : units.back(), .key = next.version}));
	}
	for (std::size_t i = 0; i < pending.size(); ++i) {
		steps.begin(units[i]);
		try {
			const auto skipped = apply_migration(db, dir, pending[i], log, steps, result);
			steps.done(units[i], lapilli::json::Json{{"skippedStatements", skipped}}, core::StepEffect::committed);
			++result.applied;
		} catch (const core::StepStopped&) {
			steps.stopped(units[i], core::StepEffect::partial);
			throw;
		} catch (const std::exception&) {
			// 1 つのファイルは 1 つの取引ではないので、前の文が残っていることがある。
			steps.failed(units[i], {"statement-failed", true, core::StepEffect::partial});
			throw;
		}
	}
}

} // namespace

MigrateResult run_migrations(Database& db, const fs::path& dir, const MigrateLog& log, const std::set<std::string>& skip, core::Steps& steps, std::size_t limit) {
	MigrateResult result;
	core::StepSequence stages(steps, steps.root(), {"prepare", "apply"});
	std::vector<PendingFile> pending;
	stages.next();
	try {
		pending = prepare_migrations(db, dir, log, skip, result);
	} catch (const DbError&) {
		stages.fail({"database-failed", true, core::StepEffect::unknown});
		throw;
	} catch (const std::exception&) {
		stages.fail({"manifest-invalid", false, core::StepEffect::none});
		throw;
	}
	if (pending.size() > limit) {
		result.remaining = pending.size() - limit;
		pending.resize(limit);
	}
	stages.next(lapilli::json::Json{{"pending", pending.size() + result.remaining}, {"renamed", result.renamed_records}}, core::StepEffect::committed);
	try {
		apply_migrations(db, dir, pending, log, steps, stages.unit(), result);
	} catch (const std::exception&) {
		stages.finish(); // 理由は、失敗した migration の段が持つ
		throw;
	}
	stages.finish(lapilli::json::Json{{"applied", result.applied}, {"skipped", result.skipped_migrations}}, core::StepEffect::committed);

	if (std::error_code ec; !fs::exists(dir, ec)) {
		log("[migrate] Migrations directory not found: " + lapilli::fs::to_utf8(dir));
		log("[migrate] Skipping migrations");
		return result;
	}
	if (result.applied > 0) {
		log("[migrate] Applied " + std::to_string(result.applied) + " migration(s)");
	} else {
		const std::string note = result.skipped_migrations > 0
		                             ? " (" + std::to_string(result.skipped_migrations) + " skipped by CERNERE_MIGRATIONS_SKIP)"
		                             : std::string();
		log("[migrate] All " + std::to_string(result.total_files - result.skipped_migrations) + " migrations already applied" + note);
	}
	return result;
}

std::vector<std::string> pending_migrations(Database& db, const fs::path& dir, const std::set<std::string>& skip) {
	std::set<std::string> done = skip;
	if (db.query("SELECT to_regclass('public._migrations')::text AS name").at(0, "name")) {
		const auto rows = db.query("SELECT version FROM _migrations");
		for (std::size_t i = 0; i < rows.size(); ++i) done.insert(rows.at(i, "version").value_or(""));
	}
	for (const auto& [from, to] : renamed_migrations_in(dir)) {
		if (done.count(from) != 0) done.insert(to);
	}
	std::vector<std::string> pending;
	for (const auto& file : list_migration_files(dir)) {
		auto version = core::sql::migration_version(file);
		if (done.count(version) == 0) pending.push_back(std::move(version));
	}
	return pending;
}

} // namespace cr::io

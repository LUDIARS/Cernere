// Domain: persistence-migration
// core/sql_split: db/migration-files.ts の splitStatements / isIgnorableMigrationError と同じ結果。

#include <set>
#include <stdexcept>

#include "core/sql_split.hpp"
#include "io/migrate.hpp"
#include "lapilli/test/check.hpp"

namespace sql = cr::core::sql;

LAPILLI_TEST("splits on semicolons and trims") {
	const auto out = sql::split_statements("CREATE TABLE a (x int);\n\n  CREATE INDEX i ON a (x) ;\n");
	LAPILLI_CHECK_EQ(out.size(), std::size_t{2});
	LAPILLI_CHECK_EQ(out[0], std::string("CREATE TABLE a (x int)"));
	LAPILLI_CHECK_EQ(out[1], std::string("CREATE INDEX i ON a (x)"));
}

LAPILLI_TEST("semicolons inside quotes, identifiers and dollar quotes are kept") {
	const auto out = sql::split_statements(
	    "INSERT INTO t VALUES ('a;b', 'it''s;'); SELECT \"we;ird\" FROM t;"
	    "CREATE FUNCTION f() RETURNS void AS $body$ BEGIN PERFORM 1; END; $body$ LANGUAGE plpgsql;"
	    "DO $$ BEGIN NULL; END $$;");
	LAPILLI_CHECK_EQ(out.size(), std::size_t{4});
	LAPILLI_CHECK_EQ(out[0], std::string("INSERT INTO t VALUES ('a;b', 'it''s;')"));
	LAPILLI_CHECK_EQ(out[1], std::string("SELECT \"we;ird\" FROM t"));
	LAPILLI_CHECK(out[2].find("PERFORM 1; END;") != std::string::npos);
	LAPILLI_CHECK_EQ(out[3], std::string("DO $$ BEGIN NULL; END $$"));
}

LAPILLI_TEST("comments: line, nested block, leading comment lines stripped") {
	const auto out = sql::split_statements(
	    "-- header; not a statement\n"
	    "/* outer /* inner; */ still; */ SELECT 1;\n"
	    "-- only comment;\n"
	    "SELECT 2 -- trailing; comment\n;");
	LAPILLI_CHECK_EQ(out.size(), std::size_t{2});
	LAPILLI_CHECK(out[0].rfind("/* outer", 0) == 0);
	LAPILLI_CHECK(out[0].find("SELECT 1") != std::string::npos);
	LAPILLI_CHECK_EQ(out[1], std::string("SELECT 2 -- trailing; comment"));
}

LAPILLI_TEST("dollar sign that is not a quote (positional parameter) does not swallow text") {
	const auto out = sql::split_statements("SELECT $1; SELECT 2;");
	LAPILLI_CHECK_EQ(out.size(), std::size_t{2});
}

LAPILLI_TEST("unterminated quote runs to the end (same as Node)") {
	const auto out = sql::split_statements("SELECT 'abc; SELECT 2;");
	LAPILLI_CHECK_EQ(out.size(), std::size_t{1});
}

LAPILLI_TEST("ignorable SQLSTATEs match migration-files.ts") {
	for (const char* code : {"42P07", "42701", "42710", "42P06", "42P04", "23505", "42P16"}) LAPILLI_CHECK(sql::is_ignorable_migration_error(code));
	for (const char* code : {"42P01", "42704", "42601", "", "23503"}) LAPILLI_CHECK(!sql::is_ignorable_migration_error(code));
}

LAPILLI_TEST("migration version") {
	LAPILLI_CHECK_EQ(sql::migration_version("001_initial.sql"), std::string("001_initial"));
	LAPILLI_CHECK_EQ(sql::migration_version("027_education-lab_vantan_user_profile.sql"), std::string("027_education-lab_vantan_user_profile"));
}

// ── CERNERE_MIGRATIONS_SKIP (migration-files.ts の resolveSkippedMigrations と同じ) ──

namespace {
const std::vector<std::string> kKnown = {"074_a", "075_b", "076_c", "080_d"};
const std::optional<std::string> kManifest = std::string(R"({"description":"x","groups":{"glab":["075_b","076_c"]}})");
} // namespace

LAPILLI_TEST("migration skip: empty means nothing; groups and versions mix") {
	LAPILLI_CHECK(cr::io::resolve_skipped_migrations("", kKnown, kManifest).empty());
	LAPILLI_CHECK(cr::io::resolve_skipped_migrations(" , ", kKnown, kManifest).empty());
	const auto glab = cr::io::resolve_skipped_migrations("glab", kKnown, kManifest);
	LAPILLI_CHECK((glab == std::set<std::string>{"075_b", "076_c"}));
	const auto mixed = cr::io::resolve_skipped_migrations(" 080_d ,glab", kKnown, kManifest);
	LAPILLI_CHECK_EQ(mixed.size(), std::size_t{3});
	// manifest が無くても version は指せる。
	LAPILLI_CHECK_EQ(cr::io::resolve_skipped_migrations("074_a", kKnown, std::nullopt).size(), std::size_t{1});
}

LAPILLI_TEST("migration skip: unknown names and broken manifests are errors") {
	const auto throws = [](std::string_view raw, const std::optional<std::string>& manifest) {
		try {
			cr::io::resolve_skipped_migrations(raw, kKnown, manifest);
		} catch (const std::runtime_error&) {
			return true;
		}
		return false;
	};
	LAPILLI_CHECK(throws("glba", kManifest));
	LAPILLI_CHECK(throws("999_x", kManifest));
	LAPILLI_CHECK(throws("glab", std::string(R"({"groups":{"glab":["999_missing"]}})")));
	LAPILLI_CHECK(throws("glab", std::string(R"({"groups":{"glab":"075_b"}})")));
	LAPILLI_CHECK(throws("glab", std::string(R"({"groups":[]})")));
	LAPILLI_CHECK(throws("glab", std::string("{not json")));
	LAPILLI_CHECK(throws("glab", std::nullopt));
}

// ── renamed-migrations.json (migration-files.ts の parseRenamedMigrations と同じ) ──

LAPILLI_TEST("renamed migrations: pairs, empty, and broken manifests") {
	const auto pairs = cr::io::parse_renamed_migrations(std::string(R"({"description":"x","renames":{"061_a":"087_a"}})"));
	LAPILLI_CHECK_EQ(pairs.size(), std::size_t{1});
	LAPILLI_CHECK_EQ(pairs.at(0).first, std::string("061_a"));
	LAPILLI_CHECK_EQ(pairs.at(0).second, std::string("087_a"));
	LAPILLI_CHECK(cr::io::parse_renamed_migrations(std::nullopt).empty());
	LAPILLI_CHECK(cr::io::parse_renamed_migrations(std::string("{}")).empty());
	const auto throws = [](const std::string& manifest) {
		try {
			cr::io::parse_renamed_migrations(manifest);
		} catch (const std::runtime_error&) {
			return true;
		}
		return false;
	};
	LAPILLI_CHECK(throws(R"({"renames":[]})"));
	LAPILLI_CHECK(throws(R"({"renames":{"a":"a"}})"));
	LAPILLI_CHECK(throws(R"({"renames":{"a":1}})"));
	LAPILLI_CHECK(throws(R"({"renames":{"a":""}})"));
	LAPILLI_CHECK(throws("[1]"));
}

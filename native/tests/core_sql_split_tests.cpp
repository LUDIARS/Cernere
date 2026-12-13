// core/sql_split: db/migration-files.ts の splitStatements / isIgnorableMigrationError と同じ結果。

#include "core/sql_split.hpp"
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

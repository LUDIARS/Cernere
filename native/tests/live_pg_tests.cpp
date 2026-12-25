// Domain: persistence-migration
// io/pg と io/migrate を実際の Postgres で: 全 migration を空の DB に 2 回適用 (2 回目は何もしない)、
// 失敗する文で止まる、_sqlx_migrations の取り込み、パラメータと NULL、取引の ROLLBACK。

#include <algorithm>
#include <filesystem>
#include <fstream>

#include "io/migrate.hpp"
#include "io/pg.hpp"
#include "lapilli/test/check.hpp"
#include "live_env.hpp"
#include "steps_fixture.hpp"

using namespace cr;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL", "CR_MIGRATIONS_DIR"};

namespace {

io::PgPool& db() {
	static io::PgPool pool(test::env_or_empty("CR_TEST_DATABASE_URL"));
	return pool;
}

void reset_schema() { db().exec_script("DROP SCHEMA IF EXISTS public CASCADE; CREATE SCHEMA public;"); }

std::filesystem::path scratch_dir(const std::string& name) {
	auto dir = std::filesystem::temp_directory_path() / ("cr-migrate-" + name);
	std::filesystem::remove_all(dir);
	std::filesystem::create_directories(dir);
	return dir;
}

void write(const std::filesystem::path& p, const std::string& text) { std::ofstream(p) << text; }

} // namespace

LAPILLI_TEST("params, nulls, sqlstate") {
	const auto rows = db().query("SELECT $1::text AS a, $2::text AS b, $3::int + 1 AS c", {std::string("x"), std::nullopt, std::string("41")});
	LAPILLI_CHECK(rows.at(0, "a") == std::optional<std::string>("x"));
	LAPILLI_CHECK(!rows.at(0, "b"));
	LAPILLI_CHECK(rows.at(0, "c") == std::optional<std::string>("42"));
	try {
		db().query("SELECT * FROM table_that_does_not_exist");
		LAPILLI_CHECK(false);
	} catch (const io::DbError& e) {
		LAPILLI_CHECK_EQ(e.sqlstate(), std::string("42P01"));
	}
	LAPILLI_CHECK(db().ping());
}

LAPILLI_TEST("a parameter with an embedded NUL is refused, not cut short") {
	try {
		db().query("SELECT $1::text AS a", {std::string("admin\0ignored", 13)});
		LAPILLI_CHECK(false);
	} catch (const io::DbError& e) {
		LAPILLI_CHECK_EQ(e.sqlstate(), std::string("22021"));
	}
	// 断った後も同じ接続をそのまま使える。
	LAPILLI_CHECK(db().query("SELECT $1::text AS a", {std::string("admin")}).at(0, "a") == std::optional<std::string>("admin"));
}

LAPILLI_TEST("transaction rolls back on exception") {
	reset_schema();
	db().query("CREATE TABLE t (x int)");
	try {
		db().transaction([](io::Database& tx) {
			tx.query("INSERT INTO t VALUES (1)");
			throw std::runtime_error("boom");
		});
	} catch (const std::runtime_error&) {
	}
	LAPILLI_CHECK(db().query("SELECT count(*) AS n FROM t").at(0, "n") == std::optional<std::string>("0"));
}

LAPILLI_TEST("all repository migrations apply on an empty database with CERNERE_MIGRATIONS_SKIP=glab, twice") {
	reset_schema();
	const std::filesystem::path dir = test::env_or_empty("CR_MIGRATIONS_DIR");
	const auto skip = io::skipped_migrations_from(dir, test::kFreshDbSkip);
	LAPILLI_CHECK_EQ(skip.size(), std::size_t{5});
	std::vector<std::string> log;
	const auto first = io::run_migrations(db(), dir, [&](const std::string& l) { log.push_back(l); }, skip);
	LAPILLI_CHECK(first.total_files > 70);
	LAPILLI_CHECK_EQ(first.skipped_migrations, std::size_t{5});
	LAPILLI_CHECK_EQ(first.applied + first.skipped_migrations, first.total_files);
	LAPILLI_CHECK(std::find(log.begin(), log.end(), "[migrate] Skipped by CERNERE_MIGRATIONS_SKIP: 075_consolidate_glab_registration.sql") != log.end());
	const auto second = io::run_migrations(db(), dir, [](const std::string&) {}, skip);
	LAPILLI_CHECK_EQ(second.applied, std::size_t{0});
	const auto n = db().query("SELECT count(*) AS n FROM _migrations");
	LAPILLI_CHECK(n.at(0, "n") == std::optional<std::string>(std::to_string(first.applied)));
	// 飛ばしたものは記録しない (後で利用先を登録してから外せば適用できる)。
	const auto rec = db().query("SELECT count(*) AS n FROM _migrations WHERE left(version, 3) BETWEEN '075' AND '079'");
	LAPILLI_CHECK(rec.at(0, "n") == std::optional<std::string>("0"));
	// 主要な表ができている。
	for (const char* table : {"users", "operation_logs", "user_profiles", "account_federations", "account_federation_members"}) {
		const auto r = db().query("SELECT to_regclass($1)::text AS t", {std::string(table)});
		LAPILLI_CHECK(r.at(0, "t") == std::optional<std::string>(table));
	}
}

LAPILLI_TEST("ignorable errors are skipped, others stop the run without recording") {
	reset_schema();
	const auto dir = scratch_dir("errors");
	write(dir / "001_a.sql", "CREATE TABLE a (x int);\nCREATE TABLE a (x int);\nALTER TABLE a ADD COLUMN x int;");
	write(dir / "002_b.sql", "CREATE TABLE b (y int);\nSELECT * FROM nope;");
	try {
		io::run_migrations(db(), dir, [](const std::string&) {});
		LAPILLI_CHECK(false);
	} catch (const io::DbError& e) {
		LAPILLI_CHECK_EQ(e.sqlstate(), std::string("42P01"));
	}
	const auto rows = db().query("SELECT version FROM _migrations ORDER BY version");
	LAPILLI_CHECK_EQ(rows.size(), std::size_t{1});
	LAPILLI_CHECK(rows.at(0, "version") == std::optional<std::string>("001_a"));
}

LAPILLI_TEST("legacy _sqlx_migrations versions are imported") {
	reset_schema();
	db().exec_script("CREATE TABLE _sqlx_migrations (version BIGINT PRIMARY KEY, description TEXT NOT NULL);"
	                 "INSERT INTO _sqlx_migrations VALUES (1, 'initial'), (2, 'google auth  and password');");
	const auto dir = scratch_dir("sqlx");
	write(dir / "001_initial.sql", "SELECT * FROM must_not_run;");
	write(dir / "002_google_auth_and_password.sql", "SELECT * FROM must_not_run;");
	write(dir / "003_new.sql", "CREATE TABLE n (z int);");
	const auto r = io::run_migrations(db(), dir, [](const std::string&) {});
	LAPILLI_CHECK_EQ(r.imported_from_sqlx, std::size_t{2});
	LAPILLI_CHECK_EQ(r.applied, std::size_t{1});
}

LAPILLI_TEST("missing directory is not an error") {
	reset_schema();
	const auto r = io::run_migrations(db(), "/nonexistent/cr-migrations", [](const std::string&) {});
	LAPILLI_CHECK_EQ(r.total_files, std::size_t{0});
}

LAPILLI_TEST("upstream finding: 075 GLab consolidation refuses an empty database") {
	// Node のランナーと同じく P0001 は無視しない。上流でこの前提が直ったらこのテストが落ちて知らせる。
	reset_schema();
	bool failed_at_075 = false;
	try {
		io::run_migrations(db(), test::env_or_empty("CR_MIGRATIONS_DIR"), [](const std::string&) {});
	} catch (const io::DbError& e) {
		failed_at_075 = e.sqlstate() == "P0001";
	}
	LAPILLI_CHECK(failed_at_075);
	const auto r = db().query("SELECT max(version) AS v FROM _migrations");
	LAPILLI_CHECK(r.at(0, "v") == std::optional<std::string>("074_education_lab_signup_fields"));
}

LAPILLI_TEST("renamed migration: an old applied record moves to the new version without re-running") {
	reset_schema();
	const std::filesystem::path dir = test::env_or_empty("CR_MIGRATIONS_DIR");
	const auto skip = io::skipped_migrations_from(dir, test::kFreshDbSkip);
	io::run_migrations(db(), dir, [](const std::string&) {}, skip);
	// 改名前の環境を作る: 087 の記録を旧 version (061_workload_authority) に戻す。
	db().query("UPDATE _migrations SET version = '061_workload_authority', applied_at = '2026-10-09T00:00:00Z' "
	           "WHERE version = '087_workload_authority'");
	std::vector<std::string> log;
	const auto r = io::run_migrations(db(), dir, [&](const std::string& l) { log.push_back(l); }, skip);
	LAPILLI_CHECK_EQ(r.renamed_records, std::size_t{1});
	LAPILLI_CHECK_EQ(r.applied, std::size_t{0});
	LAPILLI_CHECK(std::find(log.begin(), log.end(), "[migrate] Renamed applied migration: 061_workload_authority -> 087_workload_authority") != log.end());
	const auto rec = db().query("SELECT version, to_char(applied_at AT TIME ZONE 'UTC', 'YYYY-MM-DD') AS d FROM _migrations "
	                            "WHERE version LIKE '%workload_authority'");
	LAPILLI_CHECK_EQ(rec.size(), std::size_t{1});
	LAPILLI_CHECK(rec.at(0, "version") == std::optional<std::string>("087_workload_authority"));
	LAPILLI_CHECK(rec.at(0, "d") == std::optional<std::string>("2026-10-09"));  // 適用日時は引き継ぐ
	// 旧と新の両方の記録があっても、旧を消すだけ (何度流しても同じ)。
	db().query("INSERT INTO _migrations (version) VALUES ('061_workload_authority')");
	const auto again = io::run_migrations(db(), dir, [](const std::string&) {}, skip);
	LAPILLI_CHECK_EQ(again.renamed_records, std::size_t{1});
	LAPILLI_CHECK_EQ(again.applied, std::size_t{0});
	LAPILLI_CHECK(db().query("SELECT count(*) AS n FROM _migrations WHERE version LIKE '%workload_authority'").at(0, "n") ==
	              std::optional<std::string>("1"));
}

LAPILLI_TEST("migration ごとの段を知らせ、失敗した migration の名前を残す") {
	reset_schema();
	const auto dir = scratch_dir("steps");
	write(dir / "001_a.sql", "CREATE TABLE a (x int);\nCREATE TABLE a (x int);");
	write(dir / "002_b.sql", "CREATE TABLE b (y int);");
	write(dir / "003_c.sql", "CREATE TABLE c (y int);\nSELECT * FROM nope;");
	const auto quiet = [](const std::string&) {};
	test::RecordedSteps first;
	const auto done = io::run_migrations(db(), dir, quiet, {}, first, 1);
	LAPILLI_CHECK(done.applied == 1 && done.remaining == 2);
	LAPILLI_CHECK_EQ(first.events, (std::vector<std::string>{"prepare begin", "prepare done {\"pending\":3,\"renamed\":0}", "apply begin", "migration[001_a] begin", "migration[001_a] done {\"skippedStatements\":1}",
	                                                         "apply done {\"applied\":1,\"skipped\":0}"}));
	test::RecordedSteps stopped;
	stopped.stop_at = "migration[002_b]";
	try {
		io::run_migrations(db(), dir, quiet, {}, stopped);
		LAPILLI_CHECK(false);
	} catch (const core::StepStopped&) {
	}
	LAPILLI_CHECK_EQ(db().query("SELECT version FROM _migrations").size(), std::size_t{1});
	test::RecordedSteps failed;
	try {
		io::run_migrations(db(), dir, quiet, {}, failed);
		LAPILLI_CHECK(false);
	} catch (const io::DbError&) {
	}
	LAPILLI_CHECK_EQ(failed.events.at(failed.events.size() - 2), std::string("migration[003_c] failed statement-failed"));
	LAPILLI_CHECK_EQ(db().query("SELECT version FROM _migrations").size(), std::size_t{2});
}

LAPILLI_TEST("1 本だけの接続は、失敗した文の後も使え、切れたらつなぎ直さない") {
	io::PgSession session(test::env_or_empty("CR_TEST_DATABASE_URL"));
	const auto fails = [&session](const std::string& sql) {
		try {
			session.query(sql);
			return false;
		} catch (const io::DbError&) {
			return true;
		}
	};
	const auto pid = session.query("SELECT pg_backend_pid() AS pid").at(0, "pid");
	LAPILLI_CHECK(fails("SELECT * FROM nope") && session.alive());
	session.exec_script("CREATE TEMP TABLE only_here (x int)");
	try {
		session.transaction([](io::Database& tx) {
			tx.query("INSERT INTO only_here VALUES (1)");
			throw std::runtime_error("stop");
		});
		LAPILLI_CHECK(false);
	} catch (const std::runtime_error&) {
	}
	LAPILLI_CHECK(session.query("SELECT x FROM only_here").empty());
	LAPILLI_CHECK(session.query("SELECT pg_backend_pid() AS pid").at(0, "pid") == pid);
	db().query("SELECT pg_terminate_backend($1::int)", {pid});
	LAPILLI_CHECK(fails("SELECT 1") && !session.alive());
	LAPILLI_CHECK(fails("SELECT 1") && !session.alive());
}

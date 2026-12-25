// Domain: site-data-transfer
// 拠点の間のデータ移行の道具を、実際の Postgres と pg_dump / pg_restore で動かす。試験用に作った DB だけを使う。

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>

#include <sys/stat.h>

#include "app/site_data.hpp"
#include "io/pg.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/fs.hpp"
#include "lapilli/test/check.hpp"
#include "live_env.hpp"

using namespace cr;
namespace op = app::operators;
namespace fs = std::filesystem;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL"};

namespace {

const std::string source = "cr_site_source", target = "cr_site_target";

/** 試験の DB の URL を、名前だけ替えたもの。 */
std::string url_for(const std::string& database) {
	const auto url = test::env_or_empty("CR_TEST_DATABASE_URL");
	return url.substr(0, url.rfind('/') + 1) + database;
}
std::vector<std::string> databases() {
	io::PgPool db(url_for("postgres"));
	std::vector<std::string> out;
	for (const auto& row : db.query("SELECT datname FROM pg_database WHERE datname LIKE 'cr_site_%' ORDER BY datname").rows) out.push_back(*row[0]);
	return out;
}
void drop_all() {
	for (const auto& name : databases()) io::PgPool(url_for("postgres")).query("DROP DATABASE \"" + name + "\"");
}

struct Folder {
	fs::path path;
	Folder() {
		auto name = lapilli::fs::to_utf8(fs::temp_directory_path() / "cernere-live-site-XXXXXX");
		if (::mkdtemp(name.data()) == nullptr) throw std::runtime_error("mkdtemp failed");
		path = lapilli::fs::from_utf8(name);
	}
	~Folder() {
		std::error_code ignored;
		fs::remove_all(path, ignored);
	}
	[[nodiscard]] std::string file(const std::string& name) const { return lapilli::fs::to_utf8(path / name); }
};
std::string sha256_of(const std::string& path) {
	std::ifstream in(lapilli::fs::from_utf8(path), std::ios::binary);
	return lapilli::crypto::sha256_hex(std::string(std::istreambuf_iterator<char>(in), {}));
}

std::string run(const std::vector<std::string>& arguments, const std::string& database, const std::string& bin_dir = {}) {
	const auto env = [&](const std::string& name) -> std::optional<std::string> {
		if (name == "DATABASE_URL") return url_for(database);
		if (name == "CERNERE_PG_TOOLS") return "host";
		if (name == "CERNERE_PG_BIN_DIR" && !bin_dir.empty()) return bin_dir;
		return std::nullopt;
	};
	try {
		return op::run(arguments, env, [](const app::OutboundRequest&) -> app::OutboundResponse { throw std::runtime_error("unexpected request"); }).message;
	} catch (const std::exception& e) {
		return "failed: " + op::failure_message(e);
	}
}

} // namespace

LAPILLI_TEST("書き出した DB を別の名前へ復元し、2 回目は前の DB を残す") {
	drop_all();
	const Folder dir;
	io::PgPool(url_for("postgres")).query("CREATE DATABASE " + source);
	io::PgPool(url_for(source)).exec_script("CREATE TABLE people (id int PRIMARY KEY, name text NOT NULL); INSERT INTO people VALUES (1, '一郎'), (2, 'b');"
	                                        "CREATE SCHEMA \"Odd s\"; CREATE TABLE \"Odd s\".\"T-1\" (v bytea); INSERT INTO \"Odd s\".\"T-1\" VALUES ('\\x00ff');");
	const auto bundle = dir.file("site.bundle");
	const auto exported = run({"export-data", "--output", bundle}, source);
	LAPILLI_CHECK(exported.starts_with("[site-data-export] exported 2 tables ("));
	LAPILLI_CHECK(run({"export-data", "--output", bundle}, source) == "failed: site-data: output_exists" && fs::exists(bundle) && !fs::exists(bundle + ".pgdump.partial"));

	const auto import = [&] { return run({"import-data", "--input", bundle, "--sha256", sha256_of(bundle)}, target); };
	LAPILLI_CHECK_EQ(import(), std::string("[site-data-import] imported 2 tables"));
	const auto restored = [] { return *io::PgPool(url_for(target)).query("SELECT string_agg(name, ',' ORDER BY id) || encode((SELECT v FROM \"Odd s\".\"T-1\"), 'hex') FROM people").rows[0][0]; };
	LAPILLI_CHECK_EQ(restored(), std::string("一郎,b00ff"));
	io::PgPool(url_for(target)).query("DELETE FROM people");
	const auto second = import();
	LAPILLI_CHECK(second.starts_with("[site-data-import] imported 2 tables; previous database kept as " + target + "_backup_"));
	LAPILLI_CHECK_EQ(restored(), std::string("一郎,b00ff"));
	const auto kept = second.substr(second.rfind(' ') + 1);
	LAPILLI_CHECK(io::PgPool(url_for(kept)).query("SELECT 1 FROM people").empty());

	io::PgPool(url_for("postgres")).query("DROP DATABASE " + kept); // 残す名前は秒まで。同じ秒に重ならないように消す

	// 壊れた dump は pg_restore が断り、今の DB に戻る。
	auto header = app::site_data::build_header({0, "16", source, {{"public.people", 2}}, lapilli::crypto::sha256_hex("broken"), 6});
	std::ofstream(dir.path / "broken", std::ios::binary) << "CERNERE-DATA-BUNDLE\n" << lapilli::json::stringify(header) << "\nbroken";
	const auto before = databases();
	LAPILLI_CHECK_EQ(run({"import-data", "--input", dir.file("broken"), "--sha256", sha256_of(dir.file("broken"))}, target), std::string("failed: site-data: tool_failed (pg_restore exit 1)"));
	LAPILLI_CHECK(databases() == before && restored() == "一郎,b00ff");
	drop_all();
}

LAPILLI_TEST("引数の誤りと、道具の失敗") {
	drop_all();
	const Folder dir;
	for (const std::vector<std::string>& arguments : std::vector<std::vector<std::string>>{{"export-data", "--output", "relative"}, {"import-data", "--input", "rel", "--sha256", std::string(64, 'a')}, {"import-data", "--input", "/x", "--sha256", std::string(64, 'A')}}) {
		LAPILLI_CHECK(run(arguments, source).starts_with("failed: site-data: invalid_arguments"));
	}
	LAPILLI_CHECK_EQ(run({"export-data"}, source), "failed: " + op::usage());
	io::PgPool(url_for("postgres")).query("CREATE DATABASE " + source);
	LAPILLI_CHECK_EQ(run({"export-data", "--output", dir.file("x")}, source, lapilli::fs::to_utf8(dir.path)), std::string("failed: site-data: tool_failed (pg_dump could not be started)"));
	std::ofstream(dir.path / "pg_dump") << "#!/bin/sh\necho partial\necho \"cannot dump\" >&2\nexit 3\n";
	::chmod(dir.file("pg_dump").c_str(), 0700);
	LAPILLI_CHECK_EQ(run({"export-data", "--output", dir.file("x")}, source, lapilli::fs::to_utf8(dir.path)), std::string("failed: site-data: tool_failed (pg_dump exit 3)"));
	std::ofstream(dir.path / "pg_dump") << "#!/bin/sh\nkill -9 $$\n";
	LAPILLI_CHECK_EQ(run({"export-data", "--output", dir.file("x")}, source, lapilli::fs::to_utf8(dir.path)), std::string("failed: site-data: tool_failed (pg_dump exit signal)"));
	LAPILLI_CHECK(!fs::exists(dir.file("x")) && !fs::exists(dir.file("x.pgdump.partial")));
	drop_all();
}

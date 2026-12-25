// Domain: site-data-transfer
// 拠点の間のデータ移行の道具。DB と pg_dump は差し替える。server/tests/site-data/ の振る舞いを移した。

#include <concepts>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>

#include <sys/stat.h>

#include "app/site_data.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/fs.hpp"
#include "lapilli/test/check.hpp"
#include "steps_fixture.hpp"

using namespace cr;
using app::Json;
namespace sd = app::site_data;
namespace fs = std::filesystem;

namespace {

const std::string secret_url = "postgres://cernere:fixture-pass%40word@127.0.0.1:5433/cernere?sslmode=disable";
const sd::RowCounts counts{{"public._migrations", 40}, {"public.users", 3}};
const std::string dump = std::string("PGDMP fixture-custom") + '\0' + "\n\xff\xfe bytes";
const std::int64_t now = core::parse_iso8601("2026-10-11T12:34:56.789Z").value();
const std::string backup = "cernere_backup_20261011_123456";

struct Folder {
	fs::path path;
	Folder() {
		auto name = lapilli::fs::to_utf8(fs::temp_directory_path() / "cernere-site-XXXXXX");
		if (::mkdtemp(name.data()) == nullptr) throw std::runtime_error("mkdtemp failed");
		path = lapilli::fs::from_utf8(name);
	}
	~Folder() {
		std::error_code ignored;
		fs::remove_all(path, ignored);
	}
	[[nodiscard]] std::string file(const std::string& name) const { return lapilli::fs::to_utf8(path / name); }
	[[nodiscard]] std::size_t entries() const { return static_cast<std::size_t>(std::distance(fs::directory_iterator(path), {})); }
};
std::string read(const std::string& path) {
	std::ifstream in(lapilli::fs::from_utf8(path), std::ios::binary);
	return {std::istreambuf_iterator<char>(in), {}};
}
void write(const std::string& path, const std::string& bytes) { std::ofstream(lapilli::fs::from_utf8(path), std::ios::binary) << bytes; }

/** DB の代わり。名前ごとの行数だけを持ち、呼ばれた順を残す。 */
struct Fake {
	std::map<std::string, sd::RowCounts> databases;
	std::vector<std::string> calls;
	std::vector<sd::RowCounts> sequence; // あれば row_counts の答えを順に使う
	sd::RowCounts restored_counts = counts;
	std::string restored, failing;
	sd::Site site() {
		sd::Site s;
		const auto step = [this](const std::string& name, const std::string& detail) {
			calls.push_back(name + " " + detail);
			if (failing == name) throw std::runtime_error("fixture " + name + " failure");
		};
		s.database = "cernere";
		s.server_version = [] { return "17.9"; };
		s.row_counts = [this, step](const std::string& database) {
			step("counts", database);
			if (sequence.empty()) return databases.at(database);
			const auto next = sequence.front();
			sequence.erase(sequence.begin());
			return next;
		};
		s.exists = [this, step](const std::string& name) {
			step("exists", name);
			return databases.contains(name);
		};
		s.rename = [this, step](const std::string& from, const std::string& to) {
			step("rename", from + "->" + to);
			databases[to] = databases.at(from);
			databases.erase(from);
		};
		s.create = [this, step](const std::string& name) {
			step("create", name);
			databases[name] = {};
		};
		s.drop = [this, step](const std::string& name) {
			step("drop", name);
			databases.erase(name);
		};
		s.dump_to = [step](const std::string& path) {
			write(path, dump);
			step("dump", "cernere");
		};
		s.restore_from = [this, step](const std::string& database, const std::string& path, std::int64_t offset) {
			step("restore", database);
			restored = read(path).substr(static_cast<std::size_t>(offset));
			databases[database] = restored_counts;
		};
		s.now = [] { return now; };
		return s;
	}
};
template <std::invocable Fn>
std::string failure(Fn&& run) {
	try {
		run();
	} catch (const std::exception& e) {
		return e.what();
	}
	return "ok";
}
core::EnvSource env_of(std::map<std::string, std::string> values) {
	return [values = std::move(values)](const std::string& name) -> std::optional<std::string> {
		const auto it = values.find(name);
		return it == values.end() ? std::nullopt : std::optional(it->second);
	};
}

struct Bundle {
	Folder dir;
	std::string path = dir.file("cernere.bundle"), sha256;
	Bundle() {
		Fake source;
		source.databases["cernere"] = counts;
		sd::export_data(path, source.site());
		sha256 = lapilli::crypto::sha256_hex(read(path));
	}
};

} // namespace

LAPILLI_TEST("接続先を読み、パスワードは失敗にも引数にも出さない") {
	const auto target = sd::parse_target(secret_url);
	LAPILLI_CHECK(target.host == "127.0.0.1" && target.port == 5433 && target.user == "cernere" && target.password == "fixture-pass@word" && target.database == "cernere" && target.ssl_mode == "disable");
	LAPILLI_CHECK_EQ(sd::parse_target("postgresql://u@[::1]/db").host, std::string("::1"));
	LAPILLI_CHECK_EQ(sd::parse_target("postgres://u@h/db").port, 5432);
	for (const std::string url : {"mysql://u:fixture-secret@h/db", "postgres://u:fixture-secret@h/Bad-Name", "postgres://u:fixture-secret@h/a;b", "postgres://u:fixture-secret@h:99999/db", "postgres://:fixture-secret@h/db",
	                              "postgres://u:fixture-secret@/db", "not a url fixture-secret", "postgres://u:fixture-secret@h/db?nope=1"}) {
		const auto message = failure([&] { sd::parse_target(url); });
		LAPILLI_CHECK(message.starts_with("site-data: invalid_config") && message.find("fixture-secret") == std::string::npos);
	}
	const auto host = sd::invocation("pg_dump", {}, target, "cernere");
	LAPILLI_CHECK((host.command == std::vector<std::string>{"pg_dump", "--format=custom", "--host", "127.0.0.1", "--port", "5433", "--username", "cernere", "--dbname", "cernere", "--no-password"}));
	LAPILLI_CHECK((host.env == std::vector<std::pair<std::string, std::string>>{{"PGPASSWORD", "fixture-pass@word"}, {"PGSSLMODE", "disable"}}));
	const auto docker = sd::invocation("pg_restore", {{}, "docker", "cernere-postgres", {}, 5432}, target, "cernere");
	LAPILLI_CHECK((docker.command == std::vector<std::string>{"docker", "exec", "-i", "-e", "PGPASSWORD", "-e", "PGSSLMODE", "cernere-postgres", "pg_restore", "--format=custom", "--no-owner", "--no-privileges", "--role=cernere",
	                                                          "--exit-on-error", "--host", "127.0.0.1", "--port", "5432", "--username", "cernere", "--dbname", "cernere", "--no-password"}));
}

LAPILLI_TEST("道具の設定は、既定・Excubitor の設定・環境変数の順に上書きする") {
	const auto config = [](const Json& section) { return lapilli::json::stringify(Json{{"dataTransfer", section}}); };
	LAPILLI_CHECK((sd::read_tools(env_of({})) == sd::Tools{{}, "docker", "cernere-postgres", {}, {}}));
	LAPILLI_CHECK((sd::read_tools(env_of({{"CERNERE_PG_TOOLS", "host"}})) == sd::Tools{}));
	LAPILLI_CHECK((sd::read_tools(env_of({{"CERNERE_PG_BIN_DIR", "/opt/pg/bin"}})) == sd::Tools{"/opt/pg/bin", {}, {}, {}, {}}));
	std::map<std::string, std::string> env{{"EXCUBITOR_SERVICE_CONFIG_JSON", config(Json{{"pgTools", "docker"}, {"container", "infra-postgres-1"}, {"port", 5432}, {"host", nullptr}})}, {"CERNERE_PG_DOCKER", "docker.exe"}};
	LAPILLI_CHECK((sd::read_tools(env_of(env)) == sd::Tools{{}, "docker.exe", "infra-postgres-1", {}, 5432}));
	env["CERNERE_PG_CONTAINER"] = "cernere-postgres";
	env["CERNERE_PG_CONTAINER_HOST"] = "db.local";
	LAPILLI_CHECK((sd::read_tools(env_of(env)) == sd::Tools{{}, "docker.exe", "cernere-postgres", "db.local", 5432}));
	for (const std::map<std::string, std::string>& bad : std::vector<std::map<std::string, std::string>>{{{"CERNERE_PG_TOOLS", "ssh"}},
	                                                      {{"CERNERE_PG_TOOLS", "host"}, {"CERNERE_PG_BIN_DIR", "relative/bin"}},
	                                                      {{"CERNERE_PG_CONTAINER", "bad name;rm"}},
	                                                      {{"CERNERE_PG_CONTAINER_PORT", "99999"}},
	                                                      {{"CERNERE_PG_CONTAINER_HOST", "a b"}},
	                                                      {{"CERNERE_PG_DOCKER", "a;b"}},
	                                                      {{"EXCUBITOR_SERVICE_CONFIG_JSON", "{"}},
	                                                      {{"EXCUBITOR_SERVICE_CONFIG_JSON", config(Json::array())}},
	                                                      {{"EXCUBITOR_SERVICE_CONFIG_JSON", config(Json{{"container", 5}})}}}) {
		LAPILLI_CHECK(failure([&] { sd::read_tools(env_of(bad)); }).starts_with("site-data: invalid_config"));
	}
}

LAPILLI_TEST("見出しの形と検査") {
	const sd::Header header{now, "17.9", "cernere", counts, std::string(64, 'a'), 10};
	const auto built = sd::build_header(header);
	LAPILLI_CHECK_EQ(lapilli::json::stringify(built),
	                 R"({"service":"cernere","formatVersion":1,"createdAt":"2026-10-11T12:34:56.789Z","postgres":{"serverVersion":"17.9","database":"cernere"},"tables":{"public._migrations":40,"public.users":3},"dump":{"format":"pg_dump-custom","sha256":")" +
	                     std::string(64, 'a') + R"(","bytes":10},"excluded":["redis"]})");
	LAPILLI_CHECK(sd::validate_header(built).tables == counts && sd::validate_header(built).dump_bytes == 10);
	auto bad = header;
	bad.dump_sha256 = std::string(64, 'A');
	LAPILLI_CHECK(failure([&] { sd::build_header(bad); }).starts_with("site-data: bundle_invalid"));
	bad = header;
	bad.tables["public.users"] = -1;
	LAPILLI_CHECK(failure([&] { sd::build_header(bad); }).starts_with("site-data: bundle_invalid"));
	const auto with = [&built](const char* key, const Json& value) {
		auto changed = built;
		changed[key] = value;
		return failure([&] { sd::validate_header(changed); });
	};
	LAPILLI_CHECK_EQ(with("service", "glab"), std::string("site-data: service_mismatch"));
	LAPILLI_CHECK_EQ(with("formatVersion", 2), std::string("site-data: format_unsupported"));
	for (const auto& [key, value] : std::vector<std::pair<const char*, Json>>{{"createdAt", "x"}, {"createdAt", 5}, {"postgres", nullptr}, {"tables", nullptr}, {"tables", Json{{"a", 1.5}}}, {"dump", Json{{"format", "pg_dump-custom"}, {"sha256", "zz"}, {"bytes", 1}}},
	                                                                          {"excluded", "redis"}, {"excluded", Json::array({5})}}) {
		LAPILLI_CHECK_EQ(with(key, value), std::string("site-data: bundle_invalid (header fields)"));
	}
	LAPILLI_CHECK(failure([] { sd::validate_header(nullptr); }).starts_with("site-data: bundle_invalid"));

	LAPILLI_CHECK_EQ(sd::differences(counts, counts), std::string());
	LAPILLI_CHECK_EQ(sd::differences({{"a", 1}, {"b", 2}}, {{"b", 3}, {"c", 0}}), std::string("a: 1 -> absent, b: 2 -> 3, c: absent -> 0"));
	LAPILLI_CHECK(sd::differences({}, {{"a", 0}, {"b", 0}, {"c", 0}, {"d", 0}, {"e", 0}, {"f", 0}, {"g", 0}}).ends_with("e: absent -> 0, +2 more"));
	LAPILLI_CHECK_EQ(sd::backup_name("cernere", now), backup);
	LAPILLI_CHECK(failure([] { sd::backup_name("cernere\"; drop", now); }).starts_with("site-data: invalid_config"));
	LAPILLI_CHECK(failure([] { sd::backup_name(std::string(50, 'x'), now); }).starts_with("site-data: invalid_config"));
}

LAPILLI_TEST("書き出しは見出しと dump を 1 つのファイルにし、途中のファイルを残さない") {
	const Bundle bundle;
	const auto bytes = read(bundle.path);
	const std::string magic = "CERNERE-DATA-BUNDLE\n";
	LAPILLI_CHECK(bytes.starts_with(magic) && bytes.ends_with("\n" + dump));
	const auto header = lapilli::json::parse(bytes.substr(magic.size(), bytes.find('\n', magic.size()) - magic.size()));
	LAPILLI_CHECK(header.at("dump").at("sha256") == lapilli::crypto::sha256_hex(dump) && header.at("dump").at("bytes") == dump.size());
	LAPILLI_CHECK_EQ(bundle.dir.entries(), std::size_t{1});
	struct stat info {};
	LAPILLI_CHECK(::stat(bundle.path.c_str(), &info) == 0 && (info.st_mode & 0777U) == 0600U);

	const Folder dir;
	Fake source;
	source.databases["cernere"] = counts;
	write(dir.file("taken"), "previous");
	LAPILLI_CHECK_EQ(failure([&] { sd::export_data(dir.file("taken"), source.site()); }), std::string("site-data: output_exists"));
	LAPILLI_CHECK(source.calls.empty() && read(dir.file("taken")) == "previous");
	source.sequence = {counts, {{"public._migrations", 40}, {"public.users", 4}}};
	LAPILLI_CHECK_EQ(failure([&] { sd::export_data(dir.file("x"), source.site()); }), std::string("site-data: database_changed (public.users: 3 -> 4)"));
	source.failing = "dump";
	LAPILLI_CHECK_EQ(failure([&] { sd::export_data(dir.file("x"), source.site()); }), std::string("fixture dump failure"));
	LAPILLI_CHECK_EQ(dir.entries(), std::size_t{1});
}

LAPILLI_TEST("取り込みは今の DB を残して復元し、行数を確かめる") {
	const Bundle bundle;
	Fake site;
	site.databases["cernere"] = {{"public.users", 1}};
	auto done = sd::import_data(bundle.path, bundle.sha256, site.site());
	LAPILLI_CHECK(done.tables == 2 && done.backup == backup && site.restored == dump);
	LAPILLI_CHECK((site.calls == std::vector<std::string>{"exists cernere", "exists " + backup, "rename cernere->" + backup, "create cernere", "restore cernere", "counts cernere"}));
	LAPILLI_CHECK((site.databases.at(backup) == sd::RowCounts{{"public.users", 1}}));
	Fake empty;
	done = sd::import_data(bundle.path, bundle.sha256, empty.site());
	LAPILLI_CHECK(!done.backup && (empty.calls == std::vector<std::string>{"exists cernere", "create cernere", "restore cernere", "counts cernere"}));
}

LAPILLI_TEST("中身が合わなければ、DB に触れる前に断る") {
	const Bundle bundle;
	Fake site;
	const auto refused = [&](const std::string& path, std::string digest = {}) {
		if (digest.empty()) digest = lapilli::crypto::sha256_hex(read(path));
		return failure([&] { sd::import_data(path, digest, site.site()); });
	};
	const auto altered = [&](const std::string& from, const std::string& to) {
		auto bytes = read(bundle.path);
		bytes.replace(bytes.find(from), from.size(), to);
		const auto path = bundle.dir.file("altered");
		write(path, bytes);
		return refused(path);
	};
	LAPILLI_CHECK_EQ(refused(bundle.path, std::string(64, '0')), std::string("site-data: sha256_mismatch"));
	LAPILLI_CHECK_EQ(altered("\"service\":\"cernere\"", "\"service\":\"glab\""), std::string("site-data: service_mismatch"));
	LAPILLI_CHECK_EQ(altered("fixture-custom", "fixture-CUSTOM"), std::string("site-data: dump_sha256_mismatch"));
	LAPILLI_CHECK_EQ(altered("{\"service\"", "[\"service\""), std::string("site-data: bundle_invalid (header is not JSON)"));
	LAPILLI_CHECK_EQ(altered("BUNDLE", "bundle"), std::string("site-data: bundle_invalid (not a Cernere data bundle)"));
	write(bundle.dir.file("plain"), "not a bundle");
	LAPILLI_CHECK_EQ(refused(bundle.dir.file("plain")), std::string("site-data: bundle_invalid (not a Cernere data bundle)"));
	for (const auto& path : {lapilli::fs::to_utf8(bundle.dir.path), bundle.dir.file("missing")}) LAPILLI_CHECK(refused(path, std::string(64, '0')).starts_with("site-data: input_invalid"));
	fs::create_symlink(bundle.path, bundle.dir.file("link"));
	LAPILLI_CHECK(refused(bundle.dir.file("link"), bundle.sha256).starts_with("site-data: input_invalid"));
	LAPILLI_CHECK(site.calls.empty());
}

LAPILLI_TEST("失敗したら元の DB に戻し、戻せなければ残した名前を知らせる") {
	const Bundle bundle;
	const auto run = [&](Fake& site) { return failure([&] { sd::import_data(bundle.path, bundle.sha256, site.site()); }); };
	const auto existing = [] {
		Fake site;
		site.databases["cernere"] = {{"public.users", 1}};
		return site;
	};
	auto site = existing();
	site.restored_counts = {{"public.users", 3}};
	LAPILLI_CHECK_EQ(run(site), std::string("site-data: row_count_mismatch (public._migrations: 40 -> absent)"));
	LAPILLI_CHECK(site.calls.back() == "rename " + backup + "->cernere" && site.databases.size() == 1 && (site.databases.at("cernere") == sd::RowCounts{{"public.users", 1}}));
	Fake empty;
	empty.failing = "restore";
	LAPILLI_CHECK_EQ(run(empty), std::string("fixture restore failure"));
	LAPILLI_CHECK(empty.calls.back() == "drop cernere" && empty.databases.empty());
	site = existing();
	site.failing = "create"; // 作れなければ消すものは無い
	LAPILLI_CHECK_EQ(run(site), std::string("fixture create failure"));
	LAPILLI_CHECK(site.databases.contains("cernere") && site.databases.size() == 1);
	site = existing();
	site.restored_counts = {};
	site.failing = "drop";
	LAPILLI_CHECK_EQ(run(site), "site-data: rollback_failed (previous data is preserved as " + backup + ")");
	LAPILLI_CHECK(site.databases.contains(backup));
	site = existing();
	site.databases[backup] = {};
	LAPILLI_CHECK_EQ(run(site), std::string("site-data: restore_failed (backup name already in use)"));
	LAPILLI_CHECK_EQ(site.calls.size(), std::size_t{2});
}

LAPILLI_TEST("途中で止められたら、作りかけを片付けてから interrupted で終わる") {
	sd::stop_tools_on_signal();
	const Bundle bundle;
	const auto interrupted = std::string("site-data: interrupted");
	for (const int number : {SIGTERM, SIGINT}) {
		for (const auto& step : {std::string("rename"), std::string("create"), std::string("restore")}) {
			Fake fake;
			fake.databases["cernere"] = {{"public.users", 1}};
			auto site = fake.site();
			bool sent = false; // 戻す側の rename では送らない
			const auto stop = [&](const std::string& here) {
				if (here == step && !std::exchange(sent, true)) ::raise(number);
			};
			site.rename = [&stop, inner = site.rename](const std::string& from, const std::string& to) { inner(from, to); stop("rename"); };
			site.create = [&stop, inner = site.create](const std::string& name) { inner(name); stop("create"); };
			site.restore_from = [&stop, inner = site.restore_from](const std::string& name, const std::string& path, std::int64_t offset) {
				inner(name, path, offset);
				stop("restore");
			};
			LAPILLI_CHECK_EQ(failure([&] { sd::import_data(bundle.path, bundle.sha256, site); }), interrupted);
			LAPILLI_CHECK(fake.databases.size() == 1 && (fake.databases.at("cernere") == sd::RowCounts{{"public.users", 1}}));
		}
		const Folder dir;
		Fake source;
		source.databases["cernere"] = counts;
		auto site = source.site();
		site.dump_to = [number, inner = site.dump_to](const std::string& path) { inner(path); ::raise(number); };
		LAPILLI_CHECK_EQ(failure([&] { sd::export_data(dir.file("x"), site); }), interrupted);
		LAPILLI_CHECK_EQ(dir.entries(), std::size_t{0});
	}
	// 前の回に止められたことは、次の回に残らない。
	Fake again;
	LAPILLI_CHECK_EQ(sd::import_data(bundle.path, bundle.sha256, again.site()).tables, std::size_t{2});
	for (const int number : {SIGTERM, SIGINT}) ::signal(number, SIG_DFL);
}

LAPILLI_TEST("書き出しと取り込みの段を、進んだ順に知らせる") {
	const Folder dir;
	Fake source;
	source.databases["cernere"] = counts;
	test::RecordedSteps exported;
	const auto made = sd::export_data(dir.file("x"), source.site(), exported);
	const auto bytes = read(dir.file("x"));
	LAPILLI_CHECK(made.bundle_sha256 == lapilli::crypto::sha256_hex(bytes) && made.bundle_bytes == static_cast<std::int64_t>(bytes.size()));
	LAPILLI_CHECK_EQ(exported.events, (std::vector<std::string>{"check-output begin", "check-output done", "count-before begin", "count-before done {\"tables\":2}", "dump begin", "dump done",
	                                                            "count-after begin", "count-after done", "write-bundle begin",
	                                                            "write-bundle done {\"bytes\":" + std::to_string(bytes.size()) + ",\"sha256\":\"" + made.bundle_sha256 + "\"}"}));
	test::RecordedSteps taken;
	LAPILLI_CHECK_EQ(failure([&] { sd::export_data(dir.file("x"), source.site(), taken); }), std::string("site-data: output_exists"));
	LAPILLI_CHECK_EQ(taken.last(), std::string("check-output failed output-exists"));
	source.sequence = {counts, {}};
	test::RecordedSteps changed;
	LAPILLI_CHECK(failure([&] { sd::export_data(dir.file("y"), source.site(), changed); }).starts_with("site-data: database_changed"));
	LAPILLI_CHECK_EQ(changed.last(), std::string("count-after failed database-changed"));

	Fake target;
	target.databases["cernere"] = {{"public.users", 1}};
	test::RecordedSteps imported;
	sd::import_data(dir.file("x"), made.bundle_sha256, target.site(), imported);
	LAPILLI_CHECK_EQ(imported.events, (std::vector<std::string>{"verify-input begin", "verify-input done {\"tables\":2,\"bytes\":" + std::to_string(dump.size()) + "}", "replace begin", "set-aside begin",
	                                                            "set-aside done {\"backup\":\"" + backup + "\"}", "restore begin", "restore done", "count begin", "count done {\"tables\":2}",
	                                                            "replace done {\"backup\":\"" + backup + "\"}"}));
	test::RecordedSteps wrong;
	LAPILLI_CHECK_EQ(failure([&] { sd::import_data(dir.file("x"), std::string(64, '0'), target.site(), wrong); }), std::string("site-data: sha256_mismatch"));
	LAPILLI_CHECK_EQ(wrong.last(), std::string("verify-input failed checksum-mismatch"));
}

LAPILLI_TEST("取り込みの失敗は、元に戻してから replace を終える") {
	const Bundle bundle;
	const auto run = [&](Fake& site, test::RecordedSteps& steps) { return failure([&] { sd::import_data(bundle.path, bundle.sha256, site.site(), steps); }); };
	Fake site;
	site.databases["cernere"] = {{"public.users", 1}};
	site.restored_counts = {};
	test::RecordedSteps counted;
	LAPILLI_CHECK(run(site, counted).starts_with("site-data: row_count_mismatch"));
	LAPILLI_CHECK(counted.events.at(counted.events.size() - 2) == "count failed row-count-mismatch" && counted.last() == "replace done");
	site.failing = "drop";
	test::RecordedSteps stuck;
	LAPILLI_CHECK(run(site, stuck).starts_with("site-data: rollback_failed"));
	LAPILLI_CHECK_EQ(stuck.last(), std::string("replace failed rollback-failed"));

	// 復元の前に止められたら、残した DB を元の名前に戻して終わる。
	Fake stopped;
	stopped.databases["cernere"] = {{"public.users", 1}};
	test::RecordedSteps steps;
	steps.stop_at = "restore";
	LAPILLI_CHECK_EQ(run(stopped, steps), std::string("The operation was stopped"));
	LAPILLI_CHECK(stopped.calls.back() == "rename " + backup + "->cernere" && stopped.databases.size() == 1);
}

LAPILLI_TEST("取り消しの合図は、動いている手順だけを片付けて終わらせる") {
	sd::request_stop(); // 何も動いていなければ、次の回に残らない
	const Folder dir;
	Fake source;
	source.databases["cernere"] = counts;
	auto site = source.site();
	LAPILLI_CHECK_EQ(sd::export_data(dir.file("kept"), site).tables, std::size_t{2});
	site.dump_to = [inner = site.dump_to](const std::string& path) {
		inner(path);
		sd::request_stop();
	};
	LAPILLI_CHECK_EQ(failure([&] { sd::export_data(dir.file("x"), site); }), std::string("site-data: interrupted"));
	LAPILLI_CHECK_EQ(dir.entries(), std::size_t{1});
}

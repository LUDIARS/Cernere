// Domain: audit-logging
// 記録のファイル: Vestigium の形の 1 行と、認証の出来事の日別ファイル。

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <thread>
#include <vector>

#include "app/auth_http.hpp"
#include "app/logging.hpp"
#include "core/log.hpp"
#include "core/time.hpp"
#include "lapilli/fs.hpp"
#include "lapilli/json.hpp"
#include "lapilli/test/check.hpp"

using namespace cr;
using Json = lapilli::json::Json;
namespace fs = std::filesystem;

namespace {

/** テストの間だけの置き場所。 */
struct Folder {
	fs::path path;
	Folder() {
		auto name = lapilli::fs::to_utf8(fs::temp_directory_path() / "cernere-記録-XXXXXX");
		if (::mkdtemp(name.data()) == nullptr) throw std::runtime_error("mkdtemp failed");
		path = lapilli::fs::from_utf8(name);
	}
	~Folder() {
		std::error_code ignored;
		fs::remove_all(path, ignored);
	}
};

std::vector<std::string> lines(const fs::path& file) {
	std::ifstream in(file);
	std::vector<std::string> out;
	for (std::string line; std::getline(in, line);) out.push_back(line);
	return out;
}
core::EnvSource env_of(std::map<std::string, std::string> values) {
	return [values = std::move(values)](const std::string& name) -> std::optional<std::string> {
		const auto it = values.find(name);
		return it == values.end() ? std::nullopt : std::optional(it->second);
	};
}
std::string today() { return core::to_iso8601(core::now_ms()).substr(0, 10); }

} // namespace

LAPILLI_TEST("どの行も Vestigium の日別ファイルに、Node 版の console の取り込みと同じ形で書く") {
	const Folder dir;
	{
		const app::FileLogs logs(env_of({{"VESTIGIUM_LOGS_DIR", lapilli::fs::to_utf8(dir.path / "v")}, {"LOG_DIR", lapilli::fs::to_utf8(dir.path / "a")}}));
		core::log::info("[cernere] 開始");
		core::log::warn("w");
		core::log::error("e");
	}
	core::log::info("片付けた後は書かない");
	const auto found = lines(dir.path / "v" / "cernere" / (today() + ".jsonl"));
	LAPILLI_CHECK_EQ(found.size(), std::size_t{3});
	const std::vector<std::vector<std::string>> expected{{"info", "app", "[cernere] 開始"}, {"warn", "stderr", "w"}, {"error", "stderr", "e"}};
	for (std::size_t i = 0; i < found.size() && i < 3; ++i) {
		const auto row = lapilli::json::parse(found[i]);
		LAPILLI_CHECK(row.at("level") == expected[i][0] && row.at("channel") == expected[i][1] && row.at("msg") == expected[i][2]);
		LAPILLI_CHECK(row.at("service") == "cernere" && row.at("pid").is_number_integer() && !row.contains("ctx"));
		LAPILLI_CHECK(std::abs(row.at("ts").get<std::int64_t>() - core::now_ms()) < 60'000);
	}
	LAPILLI_CHECK(!fs::exists(dir.path / "a")); // 認証の出来事が無ければ作らない
}

LAPILLI_TEST("認証の出来事は日別ファイルにも 1 行ずつ残す") {
	const Folder dir;
	const auto file = dir.path / "a" / "b" / ("auth-" + today() + ".log");
	const auto env = env_of({{"VESTIGIUM_LOGS_DIR", lapilli::fs::to_utf8(dir.path / "v")}, {"LOG_DIR", lapilli::fs::to_utf8(dir.path / "a" / "b")}});
	{
		const app::FileLogs logs(env);
		std::vector<std::jthread> threads;
		for (int t = 0; t < 4; ++t) {
			threads.emplace_back([t] {
				for (int i = 0; i < 25; ++i) app::log_auth_event(i % 2 == 0 ? "user.login" : "user.login.failed", Json{{"userId", "u" + std::to_string(t)}, {"n", i}});
			});
		}
	}
	const auto found = lines(file);
	LAPILLI_CHECK_EQ(found.size(), std::size_t{100});
	for (const auto& line : found) {
		const auto row = lapilli::json::parse(line);
		LAPILLI_CHECK(row.at("level") == (row.at("event") == "user.login" ? "info" : "warn"));
	}
	const auto all = lines(dir.path / "v" / "cernere" / (today() + ".jsonl"));
	LAPILLI_CHECK(all.size() == 100 && lapilli::json::parse(all[0]).at("msg").get<std::string>().starts_with("[auth] {\"ts\":\""));
	{
		const app::FileLogs again(env); // 動かし直しても足していく
		app::log_auth_event("project.login", Json{{"projectKey", "p"}});
	}
	LAPILLI_CHECK_EQ(lines(file).size(), std::size_t{101});
}

LAPILLI_TEST("認証のファイルは設定で止められ、書けなくても処理は続く") {
	const Folder dir;
	const auto vestigium = lapilli::fs::to_utf8(dir.path / "v");
	{
		const app::FileLogs logs(env_of({{"VESTIGIUM_LOGS_DIR", vestigium}, {"LOG_DIR", lapilli::fs::to_utf8(dir.path / "a")}, {"LOG_AUTH_FILE", "FALSE"}}));
		app::log_auth_event("user.login", Json::object());
	}
	LAPILLI_CHECK(!fs::exists(dir.path / "a"));
	std::ofstream(dir.path / "file") << "x";
	{
		const app::FileLogs logs(env_of({{"VESTIGIUM_LOGS_DIR", vestigium}, {"LOG_DIR", lapilli::fs::to_utf8(dir.path / "file")}}));
		for (int i = 0; i < 3; ++i) app::log_auth_event("user.login", Json::object());
	}
	int failures = 0;
	for (const auto& line : lines(lapilli::fs::from_utf8(vestigium) / "cernere" / (today() + ".jsonl"))) failures += line.find("[auth-logger]") != std::string::npos ? 1 : 0;
	LAPILLI_CHECK_EQ(failures, 1);
}

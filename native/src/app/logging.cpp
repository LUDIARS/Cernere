// Domain: audit-logging
// @spec Cernere 設定キー リファレンス / ログ出力 (logging/*)
#include "app/logging.hpp"

#include <filesystem>
#include <fstream>
#include <mutex>

#include <portus/vestigium.hpp>

#include "core/log.hpp"
#include "core/time.hpp"
#include "lapilli/fs.hpp"
#include "lapilli/text.hpp"

namespace cr::app {

namespace {

struct AuthLog {
	std::mutex mutex;
	std::filesystem::path dir; // 空なら書かない
	std::string day;
	std::ofstream file;
	bool failing = false;

	bool append(const std::string& line) {
		const auto today = core::to_iso8601(core::now_ms()).substr(0, 10);
		if (!file.is_open() || day != today) {
			file = std::ofstream();
			std::error_code ignored; // 作れなければ、次の open が失敗する
			std::filesystem::create_directories(dir, ignored);
			file.open(dir / ("auth-" + today + ".log"), std::ios::app | std::ios::binary);
			day = today;
		}
		file << (line + "\n") << std::flush;
		if (file.good()) return true;
		file = std::ofstream(); // 次の行で開き直す
		return false;
	}
};
AuthLog& auth_log() {
	static AuthLog log;
	return log;
}

portus::LogLevel level_of(core::log::Level level) {
	switch (level) {
	case core::log::Level::warn: return portus::LogLevel::Warn;
	case core::log::Level::error: return portus::LogLevel::Error;
	case core::log::Level::info: break;
	}
	return portus::LogLevel::Info;
}

} // namespace

FileLogs::FileLogs(const core::EnvSource& env) {
	portus::VestigiumSinkOptions options;
	options.service_code = "cernere";
	options.logs_dir = env("VESTIGIUM_LOGS_DIR").value_or("");
	vestigium_ = std::make_unique<portus::VestigiumSink>(std::move(options));
	auto& auth = auth_log();
	const std::lock_guard lock(auth.mutex);
	if (lapilli::text::ascii_lower(env("LOG_AUTH_FILE").value_or("true")) != "false") auth.dir = std::filesystem::absolute(lapilli::fs::from_utf8(env("LOG_DIR").value_or("logs")));
	core::log::install([sink = vestigium_.get()](core::log::Level level, const std::string& line) {
		portus::LogRecord record;
		record.level = level_of(level);
		record.msg = line;
		record.epoch_ms = core::now_ms();
		sink->write(record);
	});
}

FileLogs::~FileLogs() {
	core::log::install({});
	auto& auth = auth_log();
	const std::lock_guard lock(auth.mutex);
	auth.dir.clear();
	auth.file = std::ofstream();
	auth.failing = false;
}

void append_auth_log(const std::string& line) {
	auto& auth = auth_log();
	bool report = false;
	{
		const std::lock_guard lock(auth.mutex);
		if (auth.dir.empty()) return;
		const bool failed = !auth.append(line);
		report = failed && !auth.failing; // 失敗が続く間は 1 回だけ
		auth.failing = failed;
	}
	if (report) core::log::error("[auth-logger] ファイル書き込み失敗");
}

} // namespace cr::app

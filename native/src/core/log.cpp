// Domain: audit-logging
// @spec Cernere 設定キー リファレンス / ログ出力 (logging/*)
#include "core/log.hpp"

#include <iostream>
#include <utility>

namespace cr::core::log {

namespace {

Sink& installed() {
	static Sink sink;
	return sink;
}

bool& stdout_reserved() {
	static bool reserved = false;
	return reserved;
}

void write(Level level, const std::string& line) {
	if (const auto& sink = installed()) sink(level, line);
	(level == Level::info && !stdout_reserved() ? std::cout : std::cerr) << (line + "\n") << std::flush;
}

} // namespace

void install(Sink sink) { installed() = std::move(sink); }
void keep_stdout_free() { stdout_reserved() = true; }
void info(const std::string& line) { write(Level::info, line); }
void warn(const std::string& line) { write(Level::warn, line); }
void error(const std::string& line) { write(Level::error, line); }

} // namespace cr::core::log

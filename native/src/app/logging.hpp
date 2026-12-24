// Domain: audit-logging
// @spec Cernere 設定キー リファレンス / ログ出力 (logging/*)
#pragma once
// 記録の置き場所 (server/src/bootstrap.ts の Vestigium、server/src/logging/auth-logger.ts)。
//   <VESTIGIUM_LOGS_DIR か ./logs>/cernere/YYYY-MM-DD.jsonl  サーバの全部の行 (Vestigium の形、14 日で消す)
//   <LOG_DIR か ./logs>/auth-YYYY-MM-DD.log                  認証の出来事だけ (JSON Lines。LOG_AUTH_FILE=false で書かない)

#include <memory>
#include <string>

#include "core/env.hpp"

namespace portus {
class VestigiumSink;
}

namespace cr::app {

/** 生きている間、記録をファイルにも書く。main の最初に 1 つだけ作る。 */
class FileLogs {
public:
	explicit FileLogs(const core::EnvSource& env);
	~FileLogs();
	FileLogs(const FileLogs&) = delete;
	FileLogs& operator=(const FileLogs&) = delete;

private:
	std::unique_ptr<portus::VestigiumSink> vestigium_;
};

/** 認証の出来事の 1 行を日付 (UTC) ごとのファイルに足す。FileLogs が無い間と、書かない設定では何もしない。失敗は 1 行記録して続ける。 */
void append_auth_log(const std::string& line);

} // namespace cr::app

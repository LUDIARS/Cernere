// Domain: audit-logging
// @spec Cernere 設定キー リファレンス / ログ出力 (logging/*)
#pragma once
// サーバの記録。標準出力・標準エラーへ 1 行ずつ書き、入れてあれば同じ行を sink にも渡す (Node 版の console と、その取り込み)。
// 1 行は改行まで含めて 1 回で書くので、複数スレッドの行は混ざらない。

#include <functional>
#include <string>

namespace cr::core::log {

enum class Level { info, warn, error };
using Sink = std::function<void(Level, const std::string&)>;

/** 起動時 (ほかのスレッドが動く前) に 1 回だけ入れる。sink はどのスレッドからも呼ばれ、例外を投げない。空なら外す。 */
void install(Sink sink);

/** 標準出力を、記録とは別の決まった形で使うコマンドのために、info も標準エラーへ書く。起動時に 1 回だけ呼ぶ。 */
void keep_stdout_free();

void info(const std::string& line);
void warn(const std::string& line);
void error(const std::string& line);

} // namespace cr::core::log

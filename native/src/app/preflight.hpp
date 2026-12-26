// Domain: platform-ops
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 6. 切り替え方 (並行稼働) / 6.1 切り替える前に要ること
#pragma once
// 起動の前の点検 (cernere-server --check)。DB も Redis も読むだけで、利用者やサービスの要求は受けない。
// 動いている Node 版の隣で、同じ設定のまま何度でも流せる。値は出さず、使えるかどうかだけを出す。

#include <filesystem>
#include <functional>
#include <string>

#include "app/config.hpp"
#include "app/mfa.hpp"
#include "io/pg.hpp"

namespace cr::app {

using PreflightLog = std::function<void(const std::string&)>;

/**
 * 起動を妨げるものが無ければ true。止めるほどではないこと (使えない機能など) は warn の行に出す。
 * try_service_link は、設定があるときだけ呼ぶ。受け口を試しに開け、開いた場所を返すか、開けない理由を例外で知らせる。
 */
bool preflight(const Config& config, const core::EnvSource& env, io::Database& db, const std::function<bool()>& redis_ping,
               const std::filesystem::path& migrations, const PreflightLog& log, const std::function<std::string()>& try_service_link);

} // namespace cr::app

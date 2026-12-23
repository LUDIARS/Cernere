#pragma once
// 起動の前の点検 (cernere-server --check)。DB も Redis も読むだけで、待ち受けもしない。
// 動いている Node 版の隣で、同じ設定のまま何度でも流せる。値は出さず、使えるかどうかだけを出す。

#include <filesystem>
#include <functional>
#include <string>

#include "app/config.hpp"
#include "app/mfa.hpp"
#include "io/pg.hpp"

namespace cr::app {

using PreflightLog = std::function<void(const std::string&)>;

/** 起動を妨げるものが無ければ true。止めるほどではないこと (使えない機能など) は warn の行に出す。 */
bool preflight(const Config& config, const core::EnvSource& env, io::Database& db, const std::function<bool()>& redis_ping,
               const std::filesystem::path& migrations, const MailSender& mail, const PreflightLog& log);

} // namespace cr::app

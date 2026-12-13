#pragma once
// /auth WS の module_request の分配 (server/src/commands.ts dispatch)。
//
// 4 層防御 (CLAUDE.md §1.2 Step 6) のうち、2 (Redis のセッション)・3 (利用者の状態 logged_in) と
// 許可待ち (pending) の判定をここで集中して行い、4 (リソースの権限) は各モジュールが行う。
// 全呼び出し (成功・失敗とも) を operation_logs に記録する (Step 8)。

#include <functional>
#include <map>
#include <string>

#include "app/session_store.hpp"

namespace cr::app {

struct CommandContext {
	const std::string& user_id;
	const std::string& session_id;
	io::Database& db;
	SessionStore& sessions;
	const Config& config;
};

using CommandHandler = std::function<Json(CommandContext& ctx, const Json& payload)>;

class Dispatcher {
public:
	Dispatcher(io::Database& db, SessionStore& sessions, const Config& config);

	void add(const std::string& module, const std::string& action, CommandHandler handler);
	[[nodiscard]] bool has_module(const std::string& module) const;

	/** 成功なら結果。失敗は AppError / io::DbError / io::RedisError (呼び出し側で command_error に)。 */
	Json dispatch(const std::string& user_id, const std::string& session_id, const std::string& module,
	              const std::string& action, const Json& payload);

private:
	Json execute(CommandContext& ctx, const std::string& module, const std::string& action, const Json& payload);
	void write_operation_log(const std::string& user_id, const std::string& session_id, const std::string& method,
	                         const Json& params, const std::string& status, const std::optional<std::string>& error);

	io::Database& db_;
	SessionStore& sessions_;
	const Config& config_;
	std::map<std::string, std::map<std::string, CommandHandler>> handlers_;
};

/** "<Module>.<Action>" (capitalize は先頭 1 文字だけ大文字)。 */
std::string method_name(const std::string& module, const std::string& action);
/** redactSensitive (lib/redact.ts): キー名に機密語を含む値を "[REDACTED]" に (深さ 12 を超えたら丸ごと)。 */
Json redact_sensitive(const Json& value, int depth = 0);
/** isAllowedWhilePending (auth/pending-allowlist.ts)。 */
bool is_allowed_while_pending(const std::string& user_id, const std::string& module, const std::string& action, const Json& payload);

/** 段階 1 で移したモジュール (profile.get / profile.set_display_name) を登録する。 */
void register_phase1_commands(Dispatcher& dispatcher);

} // namespace cr::app

#pragma once
// /auth WS の module_request の分配 (server/src/commands.ts dispatch)。
//
// 4 層防御 (CLAUDE.md §1.2 Step 6) のうち、2 (Redis のセッション)・3 (利用者の状態 logged_in) と
// 許可待ち (pending) の判定をここで集中して行い、4 (リソースの権限) は各モジュールが行う。
// 全呼び出し (成功・失敗とも) を operation_logs に記録する (Step 8)。

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "app/project_registry.hpp"
#include "app/session_store.hpp"

namespace cr::app {

class SessionRegistry;

struct CommandContext {
	const std::string& user_id;
	const std::string& session_id;
	io::Database& db;
	SessionStore& sessions;
	const Config& config;
	ProjectRegistry* projects; // /ws/project の接続状態 (managed_project.list)。無ければ接続 0 として扱う
	const SessionRegistry* presence = nullptr;
};

using CommandHandler = std::function<Json(CommandContext& ctx, const Json& payload)>;

class Dispatcher {
public:
	Dispatcher(io::Database& db, SessionStore& sessions, const Config& config);

	void add(const std::string& module, const std::string& action, CommandHandler handler);
	/**
	 * 移植済みモジュールの未知のアクションを Node 版と同じ 400 で断る。
	 * unknown_message は Node 版の文言、append_action なら末尾に ": <action>" を付ける。
	 * unported は Node 版にあって未移植のアクション (501 で断る)。
	 */
	void declare_module(const std::string& module, std::string unknown_message, bool append_action,
	                    std::vector<std::string> unported);
	void set_presence(const SessionRegistry* registry) { presence_ = registry; }
	void set_project_registry(ProjectRegistry* projects) { projects_ = projects; }
	[[nodiscard]] bool has_module(const std::string& module) const;

	/** 成功なら結果。失敗は AppError / io::DbError / io::RedisError (呼び出し側で command_error に)。 */
	Json dispatch(const std::string& user_id, const std::string& session_id, const std::string& module,
	              const std::string& action, const Json& payload, const std::string& proof = {});

private:
	[[nodiscard]] bool implements(const std::string& module, const std::string& action) const;
	Json execute(CommandContext& ctx, const std::string& module, const std::string& action, const Json& payload);
	void write_operation_log(const std::string& user_id, const std::string& session_id, const std::string& method,
	                         const Json& params, const std::string& status, const std::optional<std::string>& error);

	io::Database& db_;
	SessionStore& sessions_;
	const Config& config_;
	ProjectRegistry* projects_ = nullptr;
	const SessionRegistry* presence_ = nullptr;
	struct ModuleSpec {
		std::string unknown_message;
		bool append_action = false;
		std::set<std::string> unported;
	};
	std::map<std::string, std::map<std::string, CommandHandler>> handlers_;
	std::map<std::string, ModuleSpec> specs_;
};

/** "<Module>.<Action>" (capitalize は先頭 1 文字だけ大文字)。 */
std::string method_name(const std::string& module, const std::string& action);
/** redactSensitive (lib/redact.ts): キー名に機密語を含む値を "[REDACTED]" に (深さ 12 を超えたら丸ごと)。 */
Json redact_sensitive(const Json& value, int depth = 0);
/** isAllowedWhilePending (auth/pending-allowlist.ts)。 */
bool is_allowed_while_pending(const std::string& user_id, const std::string& module, const std::string& action, const Json& payload);

/** 移植済みの /auth モジュールを登録する (commands_self.cpp)。 */
void register_commands(Dispatcher& dispatcher);

} // namespace cr::app

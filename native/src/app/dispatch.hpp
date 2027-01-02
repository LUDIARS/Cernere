// Domain: websocket-transport
// @spec Cernere セキュリティ設計書 / 3. 破壊的操作の防御フロー / 3.2 防御の多層構造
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
	const Json* verified_claims = nullptr; // HTTP の検証済み本人情報。要求本文からは受けない。
};

using CommandHandler = std::function<Json(CommandContext& ctx, const Json& payload)>;

class Dispatcher {
public:
	Dispatcher(io::Database& db, SessionStore& sessions, const Config& config);

	void add(const std::string& module, const std::string& action, CommandHandler handler);
	/**
	 * 知らないアクションを Node 版と同じ 400 で断る。add する module には必ず要る。
	 * unknown_message は Node 版の文言、append_action なら末尾に ": <action>" を付ける。
	 */
	void declare_module(const std::string& module, std::string unknown_message, bool append_action);
	void set_presence(const SessionRegistry* registry) { presence_ = registry; }
	void set_project_registry(ProjectRegistry* projects) { projects_ = projects; }
	[[nodiscard]] bool has_module(const std::string& module) const;

	/** 成功なら結果。失敗は AppError / io::DbError / io::RedisError (呼び出し側で command_error に)。 */
	Json dispatch(const std::string& user_id, const std::string& session_id, const std::string& module,
	              const std::string& action, const Json& payload, const std::string& proof = {});

	/** HTTP で始める操作。/auth WS のセッションの代わりに、検証済みの access token が利用者を示す。 */
	struct HttpCall {
		const std::string& user_id;
		const std::string& binding; // 操作の証明と監査が使う、token の見分け (token そのものではない)
		const std::string& module;
		const std::string& action;
		const Json& payload;
		const Json* verified_claims = nullptr;
	};
	/** dispatch と同じ確かめ (回数の上限・許可待ち・操作の証明)。通らなければ、監査に残して AppError。 */
	void authorize(const HttpCall& call, const std::string& proof);
	/** authorize・実行・record をまとめて行う (サーバが組み立てる画面から)。成功なら結果。失敗は dispatch と同じ。 */
	Json call(const HttpCall& call, const std::string& proof);
	/** authorize を通った操作の結果を、監査に残す。 */
	void record(const HttpCall& call, const std::optional<std::string>& error);
	/** 確かめを通った後の、操作ごとの権限の確かめに渡すもの。 */
	[[nodiscard]] CommandContext context(const std::string& user_id, const std::string& session_id) {
		return {user_id, session_id, db_, sessions_, config_, projects_, presence_};
	}

private:
	/** 許可待ちの利用者に許した操作か。 */
	void require_approved(const std::string& user_id, const std::string& module, const std::string& action, const Json& payload);
	void require_proof(const std::string& user_id, const std::string& binding, const std::string& module, const std::string& action, const Json& payload,
	                   const std::string& proof);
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

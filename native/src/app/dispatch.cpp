// Domain: websocket-transport
// @spec Cernere セキュリティ設計書 / 3. 破壊的操作の防御フロー / 3.2 防御の多層構造
#include "app/dispatch.hpp"

#include "app/action_policy.hpp"
#include "app/command_util.hpp"
#include "app/passkey.hpp"

#include <array>

#include "core/log.hpp"
#include "lapilli/text.hpp"

namespace cr::app {

namespace {

const std::array<std::string_view, 15> sensitive_key_parts = {
    "cloudflaresubject", "assertion", "token", "secret", "password", "passwd", "credential", "authorization",
    "apikey", "api_key", "totp", "privatekey", "private_key", "email", ""};

bool is_sensitive_key(const std::string& key) {
	const std::string k = lapilli::text::ascii_lower(key);
	for (const auto part : sensitive_key_parts) {
		if (!part.empty() && k.find(part) != std::string::npos) return true;
	}
	return false;
}

std::string capitalize(const std::string& s) {
	if (s.empty()) return s;
	std::string out = s;
	if (out[0] >= 'a' && out[0] <= 'z') out[0] = static_cast<char>(out[0] - 'a' + 'A');
	return out;
}

/** 監査に残す項目。本人の申告や確認番号は、名前に機密の語が無くても伏せる。 */
Json audited_params(const std::string& module, const Json& payload) {
	if (module == "delegation" || module == "workload_authority" || module == "mcp_device") return Json{{"redacted", true}};
	Json params = payload.is_null() ? Json::object() : payload;
	if (module == "login_alert" && params.contains("code")) params["code"] = "[REDACTED]";
	if ((module == "consent" || module == "signup_fields") && params.contains("fields")) params["fields"] = "[REDACTED]";
	if (module == "signup_fields" && params.contains("returnTo")) params["returnTo"] = "[REDACTED]";
	return redact_sensitive(params);
}

} // namespace

std::string method_name(const std::string& module, const std::string& action) {
	return capitalize(module) + "." + capitalize(action);
}

Json redact_sensitive(const Json& value, int depth) {
	if (depth > 12) return "[REDACTED]";
	if (value.is_array()) {
		Json out = Json::array();
		for (const auto& v : value) out.push_back(redact_sensitive(v, depth + 1));
		return out;
	}
	if (value.is_object()) {
		Json out = Json::object();
		for (const auto& [k, v] : value.items()) out[k] = is_sensitive_key(k) ? Json("[REDACTED]") : redact_sensitive(v, depth + 1);
		return out;
	}
	return value;
}

bool is_allowed_while_pending(const std::string& user_id, const std::string& module, const std::string& action, const Json& payload) {
	static const std::array<std::string_view, 18> self_only = {
	    "profile.get", "profile.update", "profile.update_privacy", "profile.set_display_name",
	    "device_session.list", "device_session.revoke", "device_session.revoke_all",
	    "login_alert.list", "login_alert.start", "login_alert.verify", "login_alert.remove",
	    "security_event.list", "user_access.status", "user_access.apply", "user_access.withdraw",
	    "user.test_account_deletion", "signup_fields.for_return", "signup_fields.save"};
	const std::string name = module + "." + action;
	for (const auto n : self_only) {
		if (n == name) return true;
	}
	std::optional<std::string> target;
	if (payload.is_object()) {
		if (const auto it = payload.find("userId"); it != payload.end() && it->is_string()) target = it->get<std::string>();
	}
	if (name == "user.get") return target == user_id;
	if (name == "user.delete_account") return !target || *target == user_id;
	return false;
}

Dispatcher::Dispatcher(io::Database& db, SessionStore& sessions, const Config& config)
    : db_(db), sessions_(sessions), config_(config) {}

void Dispatcher::add(const std::string& module, const std::string& action, CommandHandler handler) {
	handlers_[module][action] = std::move(handler);
}

void Dispatcher::declare_module(const std::string& module, std::string unknown_message, bool append_action) {
	specs_[module] = ModuleSpec{std::move(unknown_message), append_action};
}

bool Dispatcher::has_module(const std::string& module) const { return handlers_.count(module) != 0; }

bool Dispatcher::implements(const std::string& module, const std::string& action) const {
	const auto m = handlers_.find(module);
	return m != handlers_.end() && m->second.contains(action);
}

Json Dispatcher::execute(CommandContext& ctx, const std::string& module, const std::string& action, const Json& payload) {
	const auto m = handlers_.find(module);
	if (m == handlers_.end()) {
		throw AppError(400, "Unknown module: " + module);
	}
	const auto a = m->second.find(action);
	if (a == m->second.end()) {
		const auto& spec = specs_.at(module);
		throw AppError(400, spec.unknown_message + (spec.append_action ? ": " + action : std::string()));
	}
	return a->second(ctx, payload);
}

void Dispatcher::write_operation_log(const std::string& user_id, const std::string& session_id, const std::string& method,
                                     const Json& params, const std::string& status, const std::optional<std::string>& error) {
	try {
		db_.query("INSERT INTO operation_logs (id, user_id, session_id, method, params, status, error) "
		          "VALUES ($1, $2, $3, $4, $5::jsonb, $6, $7)",
		          {random_uuid(), user_id, session_log_label(session_id), method, lapilli::json::stringify(params), status,
		           error ? io::PgValue(*error) : io::PgValue()});
	} catch (const std::exception& e) {
		// 監査の書き込み失敗は握り潰さず出す (commands.ts と同じ)。
		core::log::error(std::string("[operation_logs] insert failed (audit trail at risk): ") + e.what());
	}
}

void Dispatcher::require_approved(const std::string& user_id, const std::string& module, const std::string& action, const Json& payload) {
	const auto user = current_user_state(db_, user_id);
	if (user.effective_access_status != "active" && !is_allowed_while_pending(user_id, module, action, payload)) {
		throw AppError(403, "This account is waiting for approval. Request access from Cernere.", "approval_required");
	}
}

void Dispatcher::require_proof(const std::string& user_id, const std::string& binding, const std::string& module, const std::string& action,
                               const Json& payload, const std::string& proof) {
	const auto target = ws_proof_target(user_id, module, action, payload);
	if (!target) return;
	if (user_id.empty() || binding.empty()) throw AppError(403, "Action authentication required");
	consume_action_proof(sessions_.redis(), proof, {user_id, binding, target->action, target->resource});
}

/** 一人の利用者が、開いている接続の全部で 1 分に頼める操作の数。画面を普通に使う分には届かない。 */
constexpr std::int64_t operations_per_minute = 600;

void Dispatcher::authorize(const HttpCall& call, const std::string& proof) {
	sessions_.check_rate_limit("auth-operation:" + call.user_id, operations_per_minute, 60);
	try {
		require_approved(call.user_id, call.module, call.action, call.payload);
		require_proof(call.user_id, call.binding, call.module, call.action, call.payload, proof);
	} catch (const std::exception& e) {
		record(call, std::string(e.what()));
		throw;
	}
}

void Dispatcher::record(const HttpCall& call, const std::optional<std::string>& error) {
	write_operation_log(call.user_id, call.binding, method_name(call.module, call.action), audited_params(call.module, call.payload), error ? "error" : "ok", error);
}

Json Dispatcher::call(const HttpCall& call, const std::string& proof) {
	authorize(call, proof);
	try {
		CommandContext ctx = context(call.user_id, call.binding);
		ctx.verified_claims = call.verified_claims;
		Json result = execute(ctx, call.module, call.action, call.payload);
		record(call, std::nullopt);
		return result;
	} catch (const std::exception& e) {
		record(call, std::string(e.what()));
		throw;
	}
}

Json Dispatcher::dispatch(const std::string& user_id, const std::string& session_id, const std::string& module,
                          const std::string& action, const Json& payload, const std::string& proof) {
	// 上限を超えた分は、監査の表にも書かずに断る。
	if (!user_id.empty()) sessions_.check_rate_limit("auth-operation:" + user_id, operations_per_minute, 60);
	const std::string method = method_name(module, action);
	const Json params = audited_params(module, payload);
	try {
		if (!user_id.empty()) {
			const auto session = sessions_.get_session(session_id);
			if (!session || session->user_id != user_id) throw AppError(401, "Session revoked. Please re-authenticate.");
			const auto state = sessions_.get_user_state(user_id);
			if (!state) throw AppError(401, "Session expired. Please re-authenticate.");
			if (state->state != "logged_in") throw AppError(403, "Session not active (state=" + state->state + ")");
			require_approved(user_id, module, action, payload);
		}
		// 知らない操作では proof を消費しない。proof は監査の params に入れない。
		if (implements(module, action)) {
			require_proof(user_id, session_id.empty() ? std::string() : "ws:" + session_id, module, action, payload, proof);
		}
		CommandContext ctx = context(user_id, session_id);
		Json result = execute(ctx, module, action, payload);
		write_operation_log(user_id, session_id, method, params, "ok", std::nullopt);
		return result;
	} catch (const std::exception& e) {
		write_operation_log(user_id, session_id, method, params, "error", std::string(e.what()));
		throw;
	}
}

} // namespace cr::app

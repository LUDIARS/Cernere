#include "app/dispatch.hpp"
#include "app/command_util.hpp"
#include "app/passkey.hpp"

#include <array>
#include <iostream>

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

void Dispatcher::declare_module(const std::string& module, std::string unknown_message, bool append_action,
                                std::vector<std::string> unported) {
	specs_[module] = ModuleSpec{std::move(unknown_message), append_action, {unported.begin(), unported.end()}};
}

bool Dispatcher::has_module(const std::string& module) const { return handlers_.count(module) != 0; }

Json Dispatcher::execute(CommandContext& ctx, const std::string& module, const std::string& action, const Json& payload) {
	const auto m = handlers_.find(module);
	if (m == handlers_.end()) {
		// Node 版の既知のモジュールで未移植のものは、未知 (Unknown module) と区別して断る (PORTING.md §4)。
		static const std::array<std::string_view, 24> node_modules = {
		    "workload_authority", "device_session", "login_alert", "security_event", "user_access", "account_recovery",
		    "enterprise", "discord_bot", "organization", "member", "project_definition", "org_project",
		    "glab_membership", "user", "profile", "managed_project", "oidc_client", "mcp_connector", "mcp_grant",
		    "mcp_device", "edge_idp", "oidc_keys", "consent", "signup_fields"};
		for (const auto n : node_modules) {
			if (n == module) throw AppError(501, "module '" + module + "' is not available in this server build");
		}
		throw AppError(400, "Unknown module: " + module);
	}
	const auto a = m->second.find(action);
	if (a == m->second.end()) {
		const auto spec = specs_.find(module);
		// Node 版に無いアクションは Node 版と同じ 400。
		if (spec != specs_.end() && spec->second.unported.count(action) == 0) {
			throw AppError(400, spec->second.unknown_message + (spec->second.append_action ? ": " + action : std::string()));
		}
		// 移植済みモジュールの未移植アクションは 501 で断る。
		throw AppError(501, "action '" + module + "." + action + "' is not available in this server build");
	}
	return a->second(ctx, payload);
}

void Dispatcher::write_operation_log(const std::string& user_id, const std::string& session_id, const std::string& method,
                                     const Json& params, const std::string& status, const std::optional<std::string>& error) {
	try {
		db_.query("INSERT INTO operation_logs (id, user_id, session_id, method, params, status, error) "
		          "VALUES ($1, $2, $3, $4, $5::jsonb, $6, $7)",
		          {random_uuid(), user_id, session_id, method, lapilli::json::stringify(params), status,
		           error ? io::PgValue(*error) : io::PgValue()});
	} catch (const std::exception& e) {
		// 監査の書き込み失敗は握り潰さず出す (commands.ts と同じ)。
		std::cerr << "[operation_logs] insert failed (audit trail at risk): " << e.what() << "\n";
	}
}

Json Dispatcher::dispatch(const std::string& user_id, const std::string& session_id, const std::string& module,
                          const std::string& action, const Json& payload, const std::string& proof) {
	const std::string method = method_name(module, action);
	Json params = payload.is_null() ? Json::object() : payload;
	if (module == "login_alert" && params.contains("code")) params["code"] = "[REDACTED]";
	if ((module == "consent" || module == "signup_fields") && params.contains("fields")) params["fields"] = "[REDACTED]";
	if (module == "signup_fields" && params.contains("returnTo")) params["returnTo"] = "[REDACTED]";
	try {
		if (!user_id.empty()) {
			const auto session = sessions_.get_session(session_id);
			if (!session || session->user_id != user_id) throw AppError(401, "Session revoked. Please re-authenticate.");
			const auto state = sessions_.get_user_state(user_id);
			if (!state) throw AppError(401, "Session expired. Please re-authenticate.");
			if (state->state != "logged_in") throw AppError(403, "Session not active (state=" + state->state + ")");
			const auto user = current_user_state(db_, user_id);
			if (user.effective_access_status != "active" && !is_allowed_while_pending(user_id, module, action, payload)) {
				throw AppError(403, "This account is waiting for approval. Request access from Cernere.", "approval_required");
			}
		}
		// Only consume proofs for commands implemented by this build. Never put the proof into audit params.
		std::string resource;
		const bool alert_start = module == "login_alert" && action == "start" &&
		                         handlers_.contains(module) && handlers_.at(module).contains(action);
		if (alert_start && payload.is_object() && payload.value("channel", Json()) == "discord")
			throw AppError(501, "Discord delivery is not available in this server build");
		const bool alert_manage = alert_start || (module == "login_alert" && action == "remove");
		if (alert_manage) resource = cmd::require_str(payload, "channel");
		if (module == "account_recovery" && (action == "issue" || action == "freeze" || action == "revoke"))
			resource = cmd::require_str(payload, action == "revoke" ? "grantId" : "userId");
		if (module == "organization" && action == "delete") resource = cmd::require_str(payload, "organizationId");
		if (module == "member" && (action == "remove" || action == "update_role")) {
			resource = cmd::require_str(payload, "organizationId");
			resource += ":" + cmd::require_str(payload, "userId");
		}
		if (module == "device_session" && action == "revoke") resource = cmd::require_str(payload, "deviceId");
		if (module == "device_session" && action == "revoke_all") resource = user_id;
		if (module == "user" && action == "delete_account") resource = cmd::deletion_target(payload, user_id);
		if (module == "managed_project" && (action == "delete" || action == "rotate_secret" || action == "update_schema"))
			resource = cmd::require_str(payload, "key");
		if (module == "user_access" && action == "decide") resource = cmd::require_str(payload, "userId");
		if (module == "project_definition" && action == "delete") resource = cmd::require_str(payload, "id");
		if (module == "org_project" && action == "disable") {
			resource = cmd::require_str(payload, "organizationId");
			resource += ":" + cmd::require_str(payload, "projectDefinitionId");
		}
		if (module == "consent" && (action == "decide" || action == "revoke")) {
			resource = cmd::require_str(payload, "subjectKind");
			resource += ":" + cmd::require_str(payload, "subjectKey");
		}
		if (alert_manage || !resource.empty() || (module == "device_session" && action == "revoke_all") ||
		    (module == "user" && action == "delete_account")) {
			if (user_id.empty() || session_id.empty()) throw AppError(403, "Action authentication required");
			consume_action_proof(sessions_.redis(), proof, {user_id, "ws:" + session_id, alert_manage ? "login_alert.manage" : module + "." + action, resource});
		}
		CommandContext ctx{user_id, session_id, db_, sessions_, config_, projects_, presence_};
		Json result = execute(ctx, module, action, payload);
		write_operation_log(user_id, session_id, method,
		                    module == "workload_authority" || module == "mcp_device" ? Json{{"redacted", true}} : redact_sensitive(params),
		                    "ok", std::nullopt);
		return result;
	} catch (const std::exception& e) {
		write_operation_log(user_id, session_id, method,
		                    module == "workload_authority" || module == "mcp_device" ? Json{{"redacted", true}} : redact_sensitive(params),
		                    "error", std::string(e.what()));
		throw;
	}
}

} // namespace cr::app

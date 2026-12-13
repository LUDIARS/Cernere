#include "app/dispatch.hpp"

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
		// 移植済みモジュールの未移植アクションも同じく断る。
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
                          const std::string& action, const Json& payload) {
	const std::string method = method_name(module, action);
	const Json params = payload.is_null() ? Json::object() : payload;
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
		CommandContext ctx{user_id, session_id, db_, sessions_, config_};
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

// ── 段階 1 のモジュール ────────────────────────────────────────

namespace {

std::string iso_column(const char* column) {
	return std::string("to_char(") + column + " AT TIME ZONE 'UTC', 'YYYY-MM-DD\"T\"HH24:MI:SS.MS\"Z\"')";
}

Json parse_jsonb(const io::PgValue& v) {
	if (!v) return nullptr;
	return lapilli::json::parse(*v);
}

Json profile_get(CommandContext& ctx, const Json&) {
	const auto rows = ctx.db.query("SELECT user_id::text AS user_id, role_title, bio, expertise::text AS expertise, "
	                               "hobbies::text AS hobbies, privacy::text AS privacy, " +
	                                   iso_column("created_at") + " AS created_at, " + iso_column("updated_at") +
	                                   " AS updated_at FROM user_profiles WHERE user_id = $1 LIMIT 1",
	                               {ctx.user_id});
	Json out = Json::object();
	if (rows.empty()) {
		out["userId"] = ctx.user_id;
		out["roleTitle"] = "";
		out["bio"] = "";
		out["expertise"] = Json::array();
		out["hobbies"] = Json::array();
		out["privacy"] = Json{{"bio", true}, {"roleTitle", true}, {"expertise", true}, {"hobbies", true}};
		return out;
	}
	// drizzle の select() と同じキー (schema の宣言順・camelCase)。
	out["userId"] = rows.at(0, "user_id").value_or("");
	out["roleTitle"] = rows.at(0, "role_title").value_or("");
	out["bio"] = rows.at(0, "bio").value_or("");
	out["expertise"] = parse_jsonb(rows.at(0, "expertise"));
	out["hobbies"] = parse_jsonb(rows.at(0, "hobbies"));
	out["privacy"] = parse_jsonb(rows.at(0, "privacy"));
	out["createdAt"] = rows.at(0, "created_at").value_or("");
	out["updatedAt"] = rows.at(0, "updated_at").value_or("");
	return out;
}

Json profile_set_display_name(CommandContext& ctx, const Json& p) {
	// z.object({ displayName: z.string().trim().min(1).max(80) }).strict()
	const auto bad = [] { return AppError(400, "displayName must be 1-80 characters"); };
	if (!p.is_object() || p.size() != 1 || !p.contains("displayName") || !p["displayName"].is_string()) throw bad();
	const std::string name = lapilli::text::js_trim(p["displayName"].get<std::string>());
	const auto len = lapilli::text::js_length(name);
	if (len < 1 || len > 80) throw bad();
	ctx.db.query("UPDATE users SET display_name = $1, display_name_source = 'user', updated_at = now() WHERE id = $2",
	             {name, ctx.user_id});
	return Json{{"displayName", name}};
}

} // namespace

void register_phase1_commands(Dispatcher& dispatcher) {
	dispatcher.add("profile", "get", profile_get);
	dispatcher.add("profile", "set_display_name", profile_set_display_name);
}

} // namespace cr::app

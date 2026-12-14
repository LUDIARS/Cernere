#include "app/project_dispatch.hpp"

#include "app/user_session.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"
#include "io/redis.hpp"

namespace cr::app {

void ProjectDispatcher::add(const std::string& module, const std::string& action, ProjectHandler handler) {
	handlers_[module + "." + action] = std::move(handler);
}

void ProjectDispatcher::add_unported(const std::string& module, const std::string& action) {
	if (action.empty()) unported_modules_.insert(module);
	else unported_.insert(module + "." + action);
}

Json ProjectDispatcher::dispatch(ProjectCommandContext& ctx, const std::string& module, const std::string& action,
                                 const Json& payload) const {
	const std::string name = module + "." + action;
	if (const auto it = handlers_.find(name); it != handlers_.end()) return it->second(ctx, payload);
	if (unported_.count(name) != 0 || unported_modules_.count(module) != 0) {
		throw AppError(501, "command '" + name + "' is not available in this server build");
	}
	throw AppError(400, "Unknown command: " + name + " (project: " + ctx.project_key + ")");
}

bool is_current_project_credential(io::Database& db, const std::string& client_id, const std::string& project_key,
                                   std::int64_t credential_generation) {
	const auto rows = db.query("SELECT key, client_id, is_active, credential_generation::text AS generation "
	                           "FROM managed_projects WHERE client_id = $1 LIMIT 1",
	                           {client_id});
	if (rows.empty()) return false;
	return rows.at(0, "is_active") == std::optional<std::string>("t") && rows.at(0, "client_id") == std::optional(client_id) &&
	       rows.at(0, "key") == std::optional(project_key) &&
	       rows.at(0, "generation") == std::optional(std::to_string(credential_generation));
}

std::optional<ProjectClaims> verify_project_token_claims(const Config& config, std::string_view token, std::int64_t now_secs) {
	if (token.empty() || token.size() > core::jwt::max_token_bytes) return std::nullopt;
	Json claims;
	try {
		claims = core::jwt::verify_hs256(std::string(token), config.jwt_secret, now_secs);
		core::jwt::check_project_claims(claims);
	} catch (const core::jwt::JwtError&) {
		return std::nullopt;
	}
	// sub・projectKey は文字列、credentialGeneration は無ければ 0 (Node 版の `?? 0`)、exp は整数。
	ProjectClaims c;
	const auto sub = claims.find("sub");
	const auto key = claims.find("projectKey");
	const auto exp = claims.find("exp");
	if (sub == claims.end() || !sub->is_string() || key == claims.end() || !key->is_string()) return std::nullopt;
	if (exp == claims.end() || !core::jwt::is_js_safe_integer(*exp)) return std::nullopt;
	c.client_id = sub->get<std::string>();
	c.project_key = key->get<std::string>();
	c.exp = exp->get<std::int64_t>();
	if (const auto gen = claims.find("credentialGeneration"); gen != claims.end() && !gen->is_null()) {
		if (!core::jwt::is_js_safe_integer(*gen)) return std::nullopt;
		c.credential_generation = gen->get<std::int64_t>();
	}
	return c;
}

std::optional<ProjectClaims> resolve_project_auth(io::Database& db, const Config& config, const std::optional<std::string>& token,
                                                  std::int64_t now_secs) {
	if (!token) return std::nullopt;
	auto c = verify_project_token_claims(config, *token, now_secs);
	if (!c || !is_current_project_credential(db, c->client_id, c->project_key, c->credential_generation)) return std::nullopt;
	return c;
}

std::string public_project_command_error(const std::string& module, const std::exception& error) {
	if (module == "voluptas_survey") return "Voluptas survey command failed";
	// Node 版は DB の文言もそのまま返していた。C++ 版は内部構造を出さない (PORTING.md §4)。
	if (dynamic_cast<const io::DbError*>(&error) != nullptr || dynamic_cast<const io::RedisError*>(&error) != nullptr) {
		return "Project command failed";
	}
	const std::string message = error.what();
	return message.empty() ? "Project command failed" : message;
}

namespace {

/** requireStr (project-dispatch.ts): 空でない文字列でなければ "Missing or invalid field: <key>"。 */
std::string require_field(const Json& payload, const char* key) {
	if (payload.is_object()) {
		const auto it = payload.find(key);
		if (it != payload.end() && it->is_string() && !it->get_ref<const std::string&>().empty()) return it->get<std::string>();
	}
	throw AppError(400, std::string("Missing or invalid field: ") + key);
}

Json verify_token(ProjectCommandContext& ctx, const Json& payload) {
	// peer から渡された project トークンを Cernere が検証する (旧 get_jwks の置き換え)。
	const std::string token = require_field(payload, "token");
	const auto claims = resolve_project_auth(ctx.db, ctx.config, token, core::now_ms() / 1000);
	if (!claims) return Json{{"valid", false}};
	return Json{{"valid", true}, {"projectKey", claims->project_key}, {"clientId", claims->client_id}, {"exp", claims->exp}};
}

} // namespace

void register_project_ws_commands(ProjectDispatcher& d) {
	d.add("managed_project", "verify_token", verify_token);

	// 未移植 (Node 版にあるもの)。
	d.add_unported("enterprise");
	for (const char* a : {"list_registrations", "get_user_permissions", "get_user_data", "set_user_data", "delete_user_data",
	                      "update_schema", "store_oauth_token", "get_oauth_token", "list_oauth_tokens", "delete_oauth_token",
	                      "get_identity_claims", "resolve_user_by_claim", "list_user_data"}) {
		d.add_unported("managed_project", a);
	}
	for (const char* a : {"get", "update"}) d.add_unported("profile", a);
	for (const char* a : {"edge_assertion", "login", "register", "mfa-verify", "mfa-send-code", "passkey-login-begin",
	                      "passkey-login-finish", "passkey-signup-begin", "passkey-signup-finish"}) {
		d.add_unported("auth", a);
	}
	for (const char* a : {"list_response_statuses", "get_response", "save_response"}) d.add_unported("voluptas_survey", a);
	for (const char* a : {"register_endpoint", "unregister_endpoint", "request_peer", "verify_challenge"}) {
		d.add_unported("managed_relay", a);
	}
}

} // namespace cr::app

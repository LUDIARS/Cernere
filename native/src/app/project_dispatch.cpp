// Domain: project-definition
// @spec WebSocket プロトコル / 経路 2: `/ws/project` (プロジェクト WS)
#include "app/enterprise_session.hpp"
#include "app/service_connect.hpp"
#include "app/project_schema.hpp"
#include "app/project_dispatch.hpp"

#include "app/auth_http.hpp"
#include "app/user_session.hpp"
#include "app/consent.hpp"
#include "app/input_uuid.hpp"
#include "app/command_util.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"
#include "io/redis.hpp"

namespace cr::app {

void ProjectDispatcher::add(const std::string& module, const std::string& action, ProjectHandler handler) {
	handlers_[module + "." + action] = std::move(handler);
}

Json ProjectDispatcher::dispatch(ProjectCommandContext& ctx, const std::string& module, const std::string& action,
                                 const Json& payload) const {
	const std::string name = module + "." + action;
	if (const auto it = handlers_.find(name); it != handlers_.end()) return it->second(ctx, payload);
	throw AppError(400, "Unknown command: " + name + " (project: " + ctx.project_key + ")", "unknown_command");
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

ProjectCommandFailure classify_project_failure(const std::exception& error) {
	if (is_storage_failure(error)) return {"unavailable", true};
	const auto* app = dynamic_cast<const AppError*>(&error);
	if (app == nullptr) return {"internal", false};
	const int status = app->status();
	const bool retryable = status == 429 || status == 502 || status == 503;
	if (!app->code().empty()) return {app->code(), retryable};
	static const std::map<int, std::string> names{{400, "invalid_request"}, {401, "unauthenticated"}, {403, "forbidden"},
	                                              {404, "not_found"}, {409, "conflict"}, {410, "gone"},
	                                              {413, "too_large"}, {422, "unprocessable"}, {429, "rate_limited"},
	                                              {501, "not_implemented"}, {502, "upstream_failed"}, {503, "unavailable"}};
	const auto name = names.find(status);
	return {name == names.end() ? "internal" : name->second, retryable};
}

std::string public_project_command_error(const std::string& module, const std::exception& error) {
	if (module == "voluptas_survey") return "Voluptas survey command failed";
	// Node 版は DB の文言もそのまま返していた。C++ 版は内部構造を出さない (PORTING.md §4)。
	if (is_storage_failure(error)) return "Project command failed";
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

Json list_registrations(ProjectCommandContext& ctx, const Json& p) {
	io::PgParams params;
	if (!p.is_object()) throw AppError(400, "Invalid registration cursor");
	if (!p.empty()) {
		if (p.size() != 1 || !p.contains("after") || !p.at("after").is_string() ||
		    !is_input_uuid(p.at("after").get_ref<const std::string&>())) throw AppError(400, "Invalid registration cursor");
		params.push_back(p.at("after").get<std::string>());
	}
	const auto project = ctx.db.query("SELECT storage_slug FROM managed_projects WHERE key=$1 AND is_active", {ctx.project_key});
	if (project.empty()) throw AppError(404, "Project not found");
	const auto slug = project.at(0, "storage_slug").value_or("");
	const auto rows = ctx.db.query("SELECT user_id," + cmd::iso("created_at") + " FROM " + project_table(slug) + " " +
	                               (params.empty() ? "" : "WHERE user_id > $1::uuid ") + "ORDER BY user_id LIMIT 101", params);
	Json entries = Json::array();
	for (const auto& row : rows.rows) {
		if (entries.size() == 100) break;
		entries.push_back(Json{{"userId", *row[0]}, {"createdAt", cmd::nullable(row[1])}});
	}
	return Json{{"registrations", entries}, {"next", rows.size() > 100 ? entries.back().at("userId") : Json(nullptr)}};
}

const core::secret_box::Key &token_key(const Config &config) {
	if (!config.secret_key)
		throw AppError(503, "CERNERE_SECRET_KEY is not set — refusing to persist a secret in plaintext (RULE.md §7.2)");
	return *config.secret_key;
}
io::PgValue optional_value(const Json &p, const char *key) {
	auto v = cmd::field(p, key);
	if (!v || v->is_null())
		return {};
	if (!v->is_string())
		throw AppError(400, std::string("Missing or invalid field: ") + key);
	return v->get<std::string>();
}
Json store_oauth(ProjectCommandContext &ctx, const Json &p) {
	auto user = require_field(p, "userId"), provider = require_field(p, "provider");
	auto encrypt = [&](const char *name) -> io::PgValue {
		auto plain = optional_value(p, name);
		if (!plain)
			return {};
		return core::secret_box::encrypt(token_key(ctx.config), *plain);
	};
	const auto expires_at = optional_value(p, "expiresAt").value_or("");
	io::PgValue expires;
	if (!expires_at.empty()) {
		if (!core::parse_iso8601(expires_at)) throw AppError(400, "Missing or invalid field: expiresAt");
		expires = expires_at;
	}
	auto metadata = p.contains("metadata") && !p.at("metadata").is_null() ? p.at("metadata") : Json::object();
	if (!metadata.is_object())
		throw AppError(400, "Missing or invalid field: metadata");
	// Preserve omitted encrypted values verbatim, including legacy records.
	ctx.db.query(
	    "INSERT INTO project_oauth_tokens AS "
	    "t(project_key,user_id,provider,access_token,refresh_token,expires_at,token_type,scope,metadata) "
	    "VALUES($1,$2,$3,$4,$5,$6,$7,$8,$9) ON CONFLICT(project_key,user_id,provider) DO UPDATE SET "
	    "access_token=coalesce(excluded.access_token,t.access_token),refresh_token=coalesce(excluded.refresh_token,t."
	    "refresh_token),"
	    "expires_at=coalesce(excluded.expires_at,t.expires_at),token_type=coalesce(excluded.token_type,t.token_type),"
	    "scope=coalesce(excluded.scope,t.scope),metadata=excluded.metadata,updated_at=now()",
	    {ctx.project_key, user, provider, encrypt("accessToken"), encrypt("refreshToken"), expires,
	     optional_value(p, "tokenType"), optional_value(p, "scope"), metadata.dump()});
	return Json{{"ok", true}, {"provider", provider}};
}
Json read_oauth(ProjectCommandContext &ctx, const Json &p, bool list) {
	auto user = require_field(p, "userId");
	io::PgParams args{ctx.project_key, user};
	if (!list)
		args.push_back(require_field(p, "provider"));
	auto rows = ctx.db.query("SELECT provider,access_token,refresh_token," + cmd::iso("expires_at") +
	                             ",token_type,scope,metadata," + cmd::iso("created_at") + "," + cmd::iso("updated_at") +
	                             " FROM project_oauth_tokens WHERE project_key=$1 AND user_id=$2" +
	                             (list ? "" : " AND provider=$3 LIMIT 1"),
	                         args);
	auto decrypt = [&](const io::PgValue &v) -> Json {
		if (!v || !core::secret_box::is_encrypted(*v))
			return cmd::nullable(v);
		return core::secret_box::decrypt(token_key(ctx.config), *v);
	};
	Json out = Json::array();
	for (auto &r : rows.rows) {
		Json entry{{"provider", *r[0]},
		           {"accessToken", decrypt(r[1])},
		           {"refreshToken", decrypt(r[2])},
		           {"expiresAt", cmd::nullable(r[3])},
		           {"tokenType", cmd::nullable(r[4])},
		           {"scope", cmd::nullable(r[5])},
		           {"metadata", cmd::parse_jsonb(r[6])},
		           {"createdAt", *r[7]},
		           {"updatedAt", *r[8]}};
		if (!list)
			return entry;
		out.push_back(std::move(entry));
	}
	return list ? out : Json(nullptr);
}
Json delete_oauth(ProjectCommandContext &ctx, const Json &p) {
	ctx.db.query("DELETE FROM project_oauth_tokens WHERE project_key=$1 AND user_id=$2 AND provider=$3",
	             {ctx.project_key, require_field(p, "userId"), require_field(p, "provider")});
	return Json{{"ok", true}, {"deleted", true}};
}
} // namespace

void register_managed_relay(ProjectDispatcher& d);
void register_survey(ProjectDispatcher& d);

void register_project_ws_commands(ProjectDispatcher& d) {
	register_managed_relay(d);
	register_survey(d);
	register_project_profile(d);
	register_project_data(d);
	d.add("managed_project", "list_registrations", list_registrations);
	d.add("managed_project", "store_oauth_token", store_oauth);
	d.add("managed_project", "get_oauth_token", [](ProjectCommandContext& ctx, const Json& p) { return read_oauth(ctx, p, false); });
	d.add("managed_project", "list_oauth_tokens", [](ProjectCommandContext& ctx, const Json& p) { return read_oauth(ctx, p, true); });
	d.add("managed_project", "delete_oauth_token", delete_oauth);
	d.add("managed_project", "verify_token", verify_token);
	d.add("managed_project", "get_user_permissions", [](ProjectCommandContext& ctx, const Json& payload) {
		if (payload.contains("targetProjectKey") && payload.at("targetProjectKey") != ctx.project_key)
			throw AppError(403, "Cross-project permission access is not allowed");
		return get_user_permissions(ctx.db, ctx.project_key, require_field(payload, "userId"));
	});

	enterprise::register_project_commands(d);
	connect::register_project_commands(d);
	d.add("managed_project", "update_schema", [](ProjectCommandContext &ctx, const Json &p) {
		return update_schema(ctx.db, ctx.redis, ctx.config, ctx.project_key, p);
	});
	register_project_passkeys(d);
}

} // namespace cr::app

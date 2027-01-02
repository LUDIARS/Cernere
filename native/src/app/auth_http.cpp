// Domain: authentication
// @spec 認証フロー一覧
#include "lapilli/url.hpp"
#include "app/onsite.hpp"
#include "app/identity.hpp"
#include "app/logging.hpp"
#include "app/service.hpp"
#include "app/service_connect.hpp"
#include "app/federation_http.hpp"
#include "app/device.hpp"
#include "app/consent_flow.hpp"
#include "app/auth_http.hpp"
#include "app/oauth_link.hpp"
#include "app/passkey.hpp"
#include "app/security_event.hpp"

#include <map>
#include <regex>
#include <set>

#include "app/auth_code.hpp"
#include "app/command_util.hpp"
#include "app/federation.hpp"
#include "app/project_dispatch.hpp"
#include "app/project_registry.hpp"
#include "app/user_session.hpp"
#include "core/bcrypt.hpp"
#include "core/client_ip.hpp"
#include "core/integer.hpp"
#include "core/jwt.hpp"
#include "core/log.hpp"
#include "core/time.hpp"
#include "io/pg.hpp"
#include "io/redis.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include "core/paseto_keys.hpp"
#include "core/secret_box.hpp"

namespace cr::app {

namespace {

constexpr std::int64_t access_token_seconds = 15 * 60;
/** 使った直後の refresh token の再提示を、盗用でなく同時の更新とみなす秒数。server/src/http/auth-handler.ts と同じ値。 */
constexpr int refresh_conflict_seconds = 10;
constexpr std::int64_t service_token_seconds = 60 * 60;
constexpr std::int64_t refresh_token_days = 30;

const char* const retired_message = "This sign-in method has been retired. Sign in with a passkey.";

// 投げる側が選ぶ status はそのまま返す。表に無いものは 500。
bool known_status(int status) {
	switch (status) {
	case 400: case 401: case 403: case 404: case 409: case 410: case 413: case 422: case 429:
	case 500: case 501: case 502: case 503:
		return true;
	default:
		return false;
	}
}

Json parse_body(const std::string& body) {
	if (body.empty()) return Json::object();
	auto parsed = lapilli::json::try_parse(body);
	if (!parsed || !parsed->is_object()) return Json::object();
	return *parsed;
}

// p.x as string | undefined。文字列でない値は無いものとして扱う (Node 版は型を見ずに進んで 500 になっていた)。
std::optional<std::string> string_field(const Json& p, const char* key) {
	const auto it = p.find(key);
	if (it == p.end() || !it->is_string()) return std::nullopt;
	return it->get<std::string>();
}

bool truthy(const std::optional<std::string>& s) { return s && !s->empty(); }

AppError unauthorized(const std::string& message) { return AppError(401, message); }

HttpReply ok(Json body, int status = 200) {
	HttpReply r;
	r.status = status;
	r.body = std::move(body);
	return r;
}

} // namespace

HttpReply retired_login_result(const std::string& method) {
	Json body = Json::object();
	body["error"] = "login_method_retired";
	body["method"] = method;
	body["message"] = retired_message;
	return ok(std::move(body), 410);
}

namespace {

std::optional<Json> read_authentication_evidence(const io::PgValue& raw) {
	if (!raw) return std::nullopt;
	Json value = lapilli::json::parse(*raw);
	if (value.is_null()) return std::nullopt;
	// zod の parse 失敗 (壊れた行) は Node 版と同じく 500。
	if (!core::jwt::is_authentication_evidence(value)) throw std::runtime_error("stored authentication evidence is malformed");
	return value;
}

std::int64_t to_int(const io::PgValue& v) { return v ? core::require_integer<std::int64_t>(*v) : 0; }

// ── credential-rate-limit.ts ─────────────────────────────────

constexpr std::int64_t credential_window_secs = 300;
constexpr std::int64_t credential_per_source = 120;
constexpr std::int64_t credential_failures = 10;

std::string failure_key(const std::string& endpoint, const std::string& client_id, const std::optional<std::string>& ip) {
	return endpoint + ":fail:" + client_id + ":" + core::rate_limit_subject(ip);
}

void before_credential_check(SessionStore& sessions, const std::string& endpoint, const std::string& client_id,
                             const std::optional<std::string>& ip) {
	sessions.check_rate_limit(endpoint + ":src:" + core::rate_limit_subject(ip), credential_per_source, credential_window_secs);
	if (sessions.is_rate_limited(failure_key(endpoint, client_id, ip), credential_failures)) {
		throw AppError(429, "Rate limit exceeded. Please try again later.");
	}
}

void record_credential_failure(SessionStore& sessions, const std::string& endpoint, const std::string& client_id,
                               const std::optional<std::string>& ip) {
	sessions.record_rate_limit_hit(failure_key(endpoint, client_id, ip), credential_window_secs);
}

// ── tokens (auth/jwt.ts) ─────────────────────────────────────

std::string generate_tool_token(const Config& config, const std::string& tool_id, const std::string& owner, const Json& scopes) {
	Json c = Json::object();
	c["sub"] = tool_id;
	c["owner"] = owner;
	c["scopes"] = scopes;
	c["tokenType"] = "tool";
	return core::jwt::sign_hs256(c, config.jwt_secret, core::now_ms() / 1000, service_token_seconds);
}

} // namespace

std::string generate_project_token(const Config& config, const std::string& client_id, const std::string& project_key,
                                   std::int64_t credential_generation) {
	Json c = Json::object();
	c["sub"] = client_id;
	c["projectKey"] = project_key;
	c["credentialGeneration"] = credential_generation;
	c["tokenType"] = "project";
	return core::jwt::sign_hs256(c, config.jwt_secret, core::now_ms() / 1000, service_token_seconds);
}

namespace {

void log_project_login_failed(const std::optional<std::string>& client_id, const std::string& error, const AuthRequestCtx& ctx) {
	Json f = Json::object();
	if (client_id) f["clientId"] = *client_id;
	f["provider"] = "project_credentials";
	f["error"] = error;
	log_auth_event("project.login.failed", std::move(f), &ctx);
}

// ── actions ──────────────────────────────────────────────────

HttpReply tool_login(AuthDeps& d, const std::optional<std::string>& client_id, const std::optional<std::string>& client_secret,
                     const AuthRequestCtx& ctx) {
	if (!truthy(client_id) || !truthy(client_secret)) throw AppError(400, "client_id and client_secret are required");
	// project_login と同じ枠で数える。数えないと client_secret を回数の制限なく試せる。
	before_credential_check(d.sessions, "tool_login", *client_id, ctx.ip);
	const auto rows = d.db.query(
	    "SELECT id::text AS id, name, client_id, client_secret_hash, owner_user_id::text AS owner_user_id, "
	    "scopes::text AS scopes, is_active FROM tool_clients WHERE client_id = $1 LIMIT 1",
	    {*client_id});
	if (rows.empty() || rows.at(0, "is_active") != std::optional<std::string>("t")) {
		record_credential_failure(d.sessions, "tool_login", *client_id, ctx.ip);
		throw unauthorized("Unauthorized: Invalid client credentials");
	}
	if (!core::bcrypt::compare(*client_secret, rows.at(0, "client_secret_hash").value_or(""))) {
		record_credential_failure(d.sessions, "tool_login", *client_id, ctx.ip);
		throw unauthorized("Unauthorized: Invalid client credentials");
	}
	const std::string id = *rows.at(0, "id");
	const std::string owner = *rows.at(0, "owner_user_id");
	Json scopes = rows.at(0, "scopes") ? lapilli::json::parse(*rows.at(0, "scopes")) : Json::array();
	if (scopes.is_null()) scopes = Json::array();
	const std::string access_token = generate_tool_token(d.config, id, owner, scopes);
	d.db.query("UPDATE tool_clients SET last_used_at = now() WHERE id = $1", {id});
	Json client = Json::object();
	client["id"] = id;
	client["name"] = rows.at(0, "name").value_or("");
	client["clientId"] = *client_id;
	client["ownerUserId"] = owner;
	client["scopes"] = scopes;
	client["isActive"] = true;
	Json body = Json::object();
	body["tokenType"] = "tool";
	body["accessToken"] = access_token;
	body["expiresIn"] = 3600;
	body["client"] = std::move(client);
	return ok(std::move(body));
}

HttpReply project_login(AuthDeps& d, const std::optional<std::string>& client_id, const std::optional<std::string>& client_secret,
                        const AuthRequestCtx& ctx) {
	if (!truthy(client_id) || !truthy(client_secret)) {
		log_project_login_failed(truthy(client_id) ? client_id : std::nullopt, "missing credentials", ctx);
		throw AppError(400, "client_id and client_secret are required");
	}
	before_credential_check(d.sessions, "project_login", *client_id, ctx.ip);
	const auto rows = d.db.query(
	    "SELECT key, name, client_id, client_secret_hash, credential_generation::text AS credential_generation, is_active "
	    "FROM managed_projects WHERE client_id = $1 LIMIT 1",
	    {*client_id});
	if (rows.empty() || rows.at(0, "is_active") != std::optional<std::string>("t")) {
		record_credential_failure(d.sessions, "project_login", *client_id, ctx.ip);
		log_project_login_failed(client_id, "invalid credentials or project inactive", ctx);
		throw unauthorized("Unauthorized: Invalid project credentials");
	}
	if (!core::bcrypt::compare(*client_secret, rows.at(0, "client_secret_hash").value_or(""))) {
		record_credential_failure(d.sessions, "project_login", *client_id, ctx.ip);
		log_project_login_failed(client_id, "invalid credentials", ctx);
		throw unauthorized("Unauthorized: Invalid project credentials");
	}
	const std::string key = *rows.at(0, "key");
	const std::string access_token = generate_project_token(d.config, *client_id, key, to_int(rows.at(0, "credential_generation")));
	{
		Json f = Json::object();
		f["projectKey"] = key;
		f["clientId"] = *client_id;
		f["provider"] = "project_credentials";
		log_auth_event("project.login", std::move(f), &ctx);
	}
	Json project = Json::object();
	project["key"] = key;
	project["name"] = rows.at(0, "name").value_or("");
	project["clientId"] = *client_id;
	project["isActive"] = true;
	Json body = Json::object();
	body["tokenType"] = "project";
	body["accessToken"] = access_token;
	body["expiresIn"] = 3600;
	body["project"] = std::move(project);
	return ok(std::move(body));
}

HttpReply client_credential_login(AuthDeps& d, const Json& p, const AuthRequestCtx& ctx) {
	const auto grant = string_field(p, "grant_type");
	if (grant == std::optional<std::string>("client_credentials")) {
		return tool_login(d, string_field(p, "client_id"), string_field(p, "client_secret"), ctx);
	}
	if (grant == std::optional<std::string>("project_credentials")) {
		return project_login(d, string_field(p, "client_id"), string_field(p, "client_secret"), ctx);
	}
	return retired_login_result("password");
}

HttpReply refresh(AuthDeps& d, const Json& p) {
	const auto rt = string_field(p, "refreshToken");
	if (!truthy(rt)) throw AppError(400, "refreshToken is required");
	const std::string hashed = hash_refresh_token(*rt);
	const auto rows = d.db.query(
	    "SELECT id::text AS id, user_id::text AS user_id, device_id::text AS device_id, authentication::text AS authentication, "
	    "auth_epoch::text AS auth_epoch, (rotated_at IS NOT NULL) AS rotated, "
	    "coalesce(rotated_at > now() - make_interval(secs => $2::int), false) AS just_rotated, (now() > expires_at) AS expired "
	    "FROM refresh_sessions WHERE refresh_token = $1 LIMIT 1",
	    {hashed, std::to_string(refresh_conflict_seconds)});
	if (rows.empty()) throw unauthorized("Unauthorized: Invalid or expired refresh token");
	const std::string session_id = *rows.at(0, "id");
	const std::string user_id = *rows.at(0, "user_id");
	const auto revoke_all = [&] {
		d.db.query("DELETE FROM refresh_sessions WHERE user_id = $1", {user_id});
		Json f = Json::object();
		f["userId"] = user_id;
		log_auth_event("auth.refresh.reuseDetected", std::move(f));
		return unauthorized("Unauthorized: Refresh token reuse detected; all sessions revoked. Please sign in again.");
	};
	const auto conflict = [] { return AppError(409, "This refresh token was just used. Reload the saved token and try again.", "refresh_conflict"); };
	// 二つの画面が同じ token をほぼ同時に送った。新しい token は渡さず、ほかの session も残す。
	if (rows.at(0, "just_rotated") == std::optional<std::string>("t")) throw conflict();
	// 再提示 (既にローテーション済み) = 盗用の疑い。その利用者の refresh session をすべて失効させる。
	if (rows.at(0, "rotated") == std::optional<std::string>("t")) throw revoke_all();
	if (rows.at(0, "expired") == std::optional<std::string>("t")) throw unauthorized("Unauthorized: Invalid or expired refresh token");

	const auto users = d.db.query(
	    "SELECT role, auth_epoch::text AS auth_epoch, mfa_revision::text AS mfa_revision FROM users WHERE id = $1 LIMIT 1", {user_id});
	if (users.empty()) throw unauthorized("Unauthorized: User not found");
	const std::int64_t session_epoch = to_int(rows.at(0, "auth_epoch"));
	if (session_epoch != to_int(users.at(0, "auth_epoch"))) throw unauthorized("Refresh session was revoked");
	const auto authentication = read_authentication_evidence(rows.at(0, "authentication"));
	if (authentication &&
	    static_cast<std::int64_t>(lapilli::json::js_number_value(authentication->at("revision"))) != to_int(users.at(0, "mfa_revision"))) {
		throw unauthorized("Authentication settings changed");
	}
	const auto device_id = rows.at(0, "device_id");
	const TokenPair pair = generate_token_pair(d.db, d.config, user_id, users.at(0, "role").value_or("general"), authentication,
	                                           session_epoch, device_id);
	const std::string expires_at = core::to_iso8601(core::now_ms() + refresh_token_days * 24 * 60 * 60 * 1000);
	d.db.transaction([&](io::Database& tx) {
		// 古い行は消さずに rotated_at を刻む (再提示 = reuse を見つけるため)。新しい行は別に作る (Node 版と同じ順)。
		// 読んだ後にほかの要求が使っていたら、何も書かずに断る。
		if (tx.query("UPDATE refresh_sessions SET rotated_at = now() WHERE id = $1 AND rotated_at IS NULL RETURNING id", {session_id}).empty()) {
			throw conflict();
		}
		tx.query(
		    "INSERT INTO refresh_sessions (auth_epoch, id, user_id, refresh_token, expires_at, authentication, device_id) "
		    "VALUES ($1, $2, $3, $4, $5::timestamptz, $6::jsonb, $7)",
		    {std::to_string(pair.auth_epoch), random_uuid(), user_id, hash_refresh_token(pair.refresh_token), expires_at,
		     authentication ? io::PgValue(lapilli::json::stringify(*authentication)) : io::PgValue(), device_id});
	});
	Json body = Json::object();
	body["accessToken"] = pair.access_token;
	body["refreshToken"] = pair.refresh_token;
	return ok(std::move(body));
}

HttpReply verify(AuthDeps& d, const Json& p, const AuthRequestCtx& ctx) {
	// verify はトークンの有効性を問う口になるので、接続元ごとに 60 回 / 60 秒。
	d.sessions.check_rate_limit("verify:" + core::rate_limit_subject(ctx.ip), 60, 60);
	const auto token = string_field(p, "token");
	const auto invalid = [] { return ok(Json{{"valid", false}}); };
	if (!token || token->size() > core::jwt::max_token_bytes) return invalid();
	const std::int64_t now = core::now_ms() / 1000;
	// project トークンとして。署名・形が合わなければ利用者トークンとして試す。
	if (const auto credential = verify_project_token_claims(d.config, *token, now)) {
		// 署名が合っていても、止めた project や資格情報を出し直す前の古いトークンは通さない
		// (/ws/project の認証と同じ確かめ方)。
		if (!is_current_project_credential(d.db, credential->client_id, credential->project_key,
		                                   credential->credential_generation)) {
			return invalid();
		}
		const auto rows = d.db.query("SELECT key, name, client_id, is_active FROM managed_projects WHERE client_id = $1 LIMIT 1",
		                             {credential->client_id});
		if (rows.empty() || rows.at(0, "is_active") != std::optional<std::string>("t")) return invalid();
		Json project = Json::object();
		project["key"] = rows.at(0, "key").value_or("");
		project["name"] = rows.at(0, "name").value_or("");
		project["clientId"] = rows.at(0, "client_id").value_or("");
		Json body = Json::object();
		body["valid"] = true;
		body["tokenType"] = "project";
		body["project"] = std::move(project);
		return ok(std::move(body));
	}
	// 利用者トークンとして。失効・改ざん (AppError) は valid: false。DB / Redis の障害はそのまま投げる
	// (Node 版はすべて valid: false にしていたので、一過性の障害が「トークン失効」に見えた)。
	Json claims;
	try {
		claims = verify_user_token(d.db, d.config, *token, now);
	} catch (const AppError&) {
		return invalid();
	}
	// 呼び出し元はサービス (packages/id-cache)。利用者は連携番号と主の名前で返す (account-federation §3)。
	const auto identity = load_service_identity(d.db, claims["sub"].get<std::string>());
	if (!identity) return invalid();
	Json user = Json::object();
	user["id"] = identity->subject;
	user["name"] = identity->display_name;
	user["email"] = nullptr; // 欄は残し、値は常に空 (PORTING.md §4)
	user["role"] = identity->role;
	Json body = Json::object();
	body["valid"] = true;
	body["tokenType"] = "user";
	body["user"] = std::move(user);
	return ok(std::move(body));
}

HttpReply unlink_provider(AuthDeps &d, const Json &body, const std::string &header, const AuthRequestCtx &ctx) {
	const auto token = core::jwt::extract_bearer(header);
	if (!token)
		throw unauthorized("Unauthorized: No token provided");
	auto provider = string_field(body, "provider").value_or("");
	if (provider != "github" && provider != "google" && provider != "discord")
		throw AppError(400, "Unsupported OAuth provider");
	auto claims = verify_user_token(d.db, d.config, *token, core::now_ms() / 1000);
	auto user = claims.at("sub").get<std::string>();
	consume_action_proof(d.sessions.redis(), ctx.action_proof, {user, http_action_binding(*token), "oauth.unlink", provider});
	d.db.transaction([&](io::Database &tx) {
		tx.query("SELECT id FROM users WHERE id=$1 FOR UPDATE", {user});
		assert_user_session_current(tx, d.config, claims);
		if (tx.query("SELECT id FROM passkeys WHERE user_id=$1 AND revoked_at IS NULL LIMIT 1 FOR SHARE", {user}).empty())
			throw AppError(403, "Action authentication required");
		if (provider == "github") {
			tx.query("UPDATE users SET github_id=NULL,updated_at=now() WHERE id=$1", {user});
			return;
		}
		// Queue the last alert before removing the verified destination. No provider credentials are read.
		auto targets = tx.query("SELECT id,verified_at FROM login_alert_targets WHERE user_id=$1 AND channel=$2 "
		                        "AND removed_at IS NULL FOR UPDATE", {user, provider});
		for (const auto &row : targets.rows) {
			if (row[1])
				record_security_event(tx, user, "alert_target.removed", Json{{"channel", provider}});
			tx.query("UPDATE login_alert_targets SET removed_at=now() WHERE id=$1", {row[0]});
		}
		if (provider == "google")
			tx.query("UPDATE users SET google_id=NULL,google_verified_email=NULL,google_access_token=NULL,"
			         "google_refresh_token=NULL,google_token_expires_at=NULL,google_scopes=NULL,updated_at=now() WHERE id=$1",
			         {user});
		else
			tx.query("UPDATE users SET discord_id=NULL,discord_username=NULL,updated_at=now() WHERE id=$1", {user});
	});
	log_auth_event("user.oauth", Json{{"userId", user}, {"provider", provider}, {"linked", false}}, &ctx);
	return ok(Json{{"ok", true}});
}

HttpReply me(AuthDeps& d, const std::string& auth_header) {
	const auto token = core::jwt::extract_bearer(auth_header);
	if (!token) throw unauthorized("Unauthorized: No token provided");
	if (token->size() > core::jwt::max_token_bytes) throw unauthorized("Invalid or expired token");
	const Json claims = verify_user_token(d.db, d.config, *token, core::now_ms() / 1000);
	const std::string user_id = claims["sub"].get<std::string>();
	const auto rows = d.db.query(
	    "SELECT u.id::text AS id, u.display_name, u.google_id, u.github_id::text AS github_id, u.discord_id, "
	    "u.discord_username, (u.password_hash IS NOT NULL AND u.password_hash <> '') AS has_password, "
	    "u.google_scopes::text AS google_scopes, "
	    "(SELECT count(*) FROM passkeys p WHERE p.user_id = u.id AND p.revoked_at IS NULL)::text AS passkeys "
	    "FROM users u WHERE u.id = $1 LIMIT 1",
	    {user_id});
	if (rows.empty()) throw unauthorized("Unauthorized: User not found");
	const auto present = [&](const char* column) {
		const auto v = rows.at(0, column);
		return v.has_value() && !v->empty();
	};
	Json scopes = Json::array();
	if (const auto raw = rows.at(0, "google_scopes")) {
		Json parsed = lapilli::json::parse(*raw);
		if (!parsed.is_null()) scopes = std::move(parsed);
	}
	Json body = Json::object();
	body["id"] = user_id;
	body["name"] = rows.at(0, "display_name").value_or("");
	body["email"] = nullptr; // 欄は残し、値は常に空 (PORTING.md §4)
	// role は有効な role (連携していれば主の role、account-federation §3.1)。
	body["role"] = current_user_state(d.db, user_id).role;
	body["hasGoogleAuth"] = present("google_id");
	// github_id は bigint。0 は JS では偽 (!!0 === false) なので同じに扱う。
	body["hasGitHubAuth"] = present("github_id") && *rows.at(0, "github_id") != "0";
	body["hasDiscordAuth"] = present("discord_id");
	body["discordUsername"] = rows.at(0, "discord_username") ? Json(*rows.at(0, "discord_username")) : Json(nullptr);
	body["hasPassword"] = rows.at(0, "has_password") == std::optional<std::string>("t");
	body["hasPasskey"] = to_int(rows.at(0, "passkeys")) > 0;
	body["googleScopes"] = std::move(scopes);
	return ok(std::move(body));
}

HttpReply service_token(AuthDeps& d, const Json& p, const AuthRequestCtx& ctx) {
	const std::string client_id = string_field(p, "client_id").value_or("");
	const std::string client_secret = string_field(p, "client_secret").value_or("");
	const std::string target_key = lapilli::text::js_trim(string_field(p, "target_project_key").value_or(""));
	if (client_id.empty() || client_secret.empty() || target_key.empty()) {
		throw AppError(400, "client_id, client_secret, and target_project_key are required");
	}
	before_credential_check(d.sessions, "service_token", client_id, ctx.ip);
	const auto caller = d.db.query(
	    "SELECT key, storage_slug, client_secret_hash, is_active, schema_definition::text AS schema_definition "
	    "FROM managed_projects WHERE client_id = $1 LIMIT 1",
	    {client_id});
	if (caller.empty() || caller.at(0, "is_active") != std::optional<std::string>("t") ||
	    !core::bcrypt::compare(client_secret, caller.at(0, "client_secret_hash").value_or(""))) {
		record_credential_failure(d.sessions, "service_token", client_id, ctx.ip);
		log_project_login_failed(client_id, "invalid service-token credentials", ctx);
		throw unauthorized("Invalid project credentials");
	}
	const auto target = d.db.query("SELECT storage_slug, is_active FROM managed_projects WHERE key = $1 LIMIT 1", {target_key});
	if (target.empty() || target.at(0, "is_active") != std::optional<std::string>("t")) {
		throw AppError(404, "Target project '" + target_key + "' not found or inactive");
	}
	const Json scopes = declared_service_scopes(caller.at(0, "schema_definition"));
	if (scopes.empty()) throw AppError(403, "Project '" + *caller.at(0, "key") + "' declares no service_scopes");
	if (!d.config.paseto) throw AppError(503, "service-token signing unavailable: PASETO keys not configured");
	const std::string subject = *caller.at(0, "storage_slug");
	const std::string audience = *target.at(0, "storage_slug");
	const std::int64_t now = core::now_ms();
	Json claims = Json::object();
	claims["kind"] = "service";
	claims["sub"] = subject;
	claims["aud"] = audience;
	claims["scope"] = scopes;
	claims["iat"] = core::to_iso8601(now);
	claims["exp"] = core::to_iso8601(now + service_paseto_ttl_sec * 1000);
	claims["jti"] = random_uuid();
	Json body = Json::object();
	body["tokenType"] = "service";
	body["accessToken"] = core::paseto::sign(*d.config.paseto, claims);
	body["expiresIn"] = service_paseto_ttl_sec;
	body["subject"] = subject;
	body["audience"] = audience;
	body["scope"] = scopes;
	body["alg"] = "EdDSA";
	return ok(std::move(body));
}

HttpReply project_user_token(AuthDeps& d, const Json& p, const std::string& auth_header) {
	const auto token = core::jwt::extract_bearer(auth_header);
	if (!token) throw unauthorized("Unauthorized: No token provided");
	if (token->size() > core::jwt::max_token_bytes) throw unauthorized("Invalid or expired token");
	const Json claims = verify_user_token(d.db, d.config, *token, core::now_ms() / 1000);
	const std::string user_id = claims["sub"].get<std::string>();
	// サービスへの user×project token は許可済みのユーザーにだけ出す (連携していれば主の許可状態)。
	require_service_access(d.db, user_id);
	// project_key ?? project_id (?? は undefined / null だけを飛ばす)。
	std::optional<std::string> project_key;
	const auto key_it = p.find("project_key");
	const Json* key_value = key_it != p.end() && !key_it->is_null() ? &*key_it : nullptr;
	if (key_value == nullptr) {
		const auto id_it = p.find("project_id");
		if (id_it != p.end() && !id_it->is_null()) key_value = &*id_it;
	}
	if (key_value && key_value->is_string() && !key_value->get_ref<const std::string&>().empty()) {
		project_key = key_value->get<std::string>();
	}
	if (!project_key) throw AppError(400, "project_key is required");
	d.sessions.check_rate_limit("project_user_token:" + user_id + ":" + *project_key, 60, 60);
	const auto project = d.db.query("SELECT key, is_active, schema_definition::text AS schema_definition FROM managed_projects WHERE key = $1 LIMIT 1",
	                                {*project_key});
	if (project.empty() || project.at(0, "is_active") != std::optional<std::string>("t")) {
		throw AppError(404, "project '" + *project_key + "' not found or inactive");
	}
	// sub は連携番号、role・表示名は主のもの (account-federation §3)。
	const auto identity = load_service_identity(d.db, user_id);
	if (!identity) throw unauthorized("Unauthorized: User not found");
	const auto user = d.db.query("SELECT login, display_name, role FROM users WHERE id = $1 LIMIT 1", {identity->primary_user_id});
	if (user.empty()) throw unauthorized("Unauthorized: User not found");
	const std::string hub_url = lapilli::text::js_trim(string_field(p, "hub_url").value_or(""));
	std::string display_name = lapilli::text::js_trim(user.at(0, "display_name").value_or(user.at(0, "login").value_or("")));
	if (display_name.empty()) display_name = "user-" + identity->subject.substr(0, 8);
	if (hub_url.empty()) throw AppError(400, "hub_url is required for project-token (HS256 fallback removed; aud is mandatory)");
	if (!d.config.paseto) {
		throw std::runtime_error(
		    "project-token signing unavailable: PASETO keys not configured (set CERNERE_PASETO_SECRET_KEY / _PUBLIC_KEY)");
	}
	if (auto challenge = project_onsite(d, cmd::parse_jsonb(project.at(0, "schema_definition")), *project_key,
	                                    hub_url, user_id, *token, string_field(p, "mfaToken").value_or("")))
		return ok(std::move(*challenge), 403);
	constexpr std::int64_t token_ttl = 15 * 60;
	core::paseto::ProjectTokenParams params;
	params.user_id = identity->subject;
	params.project_key = *project.at(0, "key");
	params.role = user.at(0, "role").value_or("general");
	params.display_name = display_name;
	params.audience = hub_url;
	params.ttl_sec = token_ttl;
	const std::string access_token =
	    core::paseto::sign(*d.config.paseto, core::paseto::project_claims(params, core::now_ms(), random_uuid()));
	Json body = Json::object();
	body["tokenType"] = "user_for_project";
	body["accessToken"] = access_token;
	body["expiresIn"] = token_ttl;
	body["projectKey"] = params.project_key;
	body["userId"] = identity->subject;
	body["displayName"] = display_name;
	body["audience"] = hub_url;
	body["alg"] = "EdDSA";
	return ok(std::move(body));
}

// launch-credentials.ts の UUID_RE (版 1〜5・variant 8/9/a/b、大文字小文字を問わない)。
bool is_launch_uuid(std::string_view s) {
	if (s.size() != 36) return false;
	auto hex = [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); };
	for (std::size_t i = 0; i < s.size(); ++i) {
		if (i == 8 || i == 13 || i == 18 || i == 23) {
			if (s[i] != '-') return false;
		} else if (!hex(s[i])) {
			return false;
		}
	}
	if (s[14] < '1' || s[14] > '5') return false;
	const char v = static_cast<char>(s[19] | 0x20);
	return v == '8' || v == '9' || v == 'a' || v == 'b';
}

struct LaunchIssue {
	std::string client_id;
	std::string issued_at;
	std::int64_t generation = 0;
	bool idempotent = false;
};

// issueProjectLaunchCredential (project/launch-credentials.ts)。
Json issue_project_launch_credential(AuthDeps& d, const std::string& issuer_key, const std::string& target_key,
                                     const std::string& launch_id, const std::string& client_secret) {
	if (!is_launch_uuid(launch_id)) throw AppError(400, "launch_id must be a UUID");
	if (lapilli::text::js_trim(target_key).empty()) throw AppError(400, "target_project_key is required");
	if (lapilli::text::js_length(client_secret) < 32) {
		throw AppError(400, "target_client_secret must be at least 32 characters");
	}
	const auto admins = d.db.query("SELECT id FROM users WHERE role = 'admin'");
	if (admins.empty()) throw AppError(400, "Cernere has no admin user for the launched service");

	LaunchIssue issued;
	d.db.transaction([&](io::Database& tx) {
		// target ごとに直列にし、同時の launch で今の hash と有効な履歴がねじれないようにする。
		tx.query("SELECT pg_advisory_xact_lock(hashtext($1))", {"project-launch:" + target_key});
		const auto grant = tx.query(
		    "SELECT is_active FROM project_credential_issuers WHERE target_project_key = $1 AND issuer_project_key = $2 LIMIT 1",
		    {target_key, issuer_key});
		if (grant.empty() || grant.at(0, "is_active") != std::optional<std::string>("t")) {
			throw AppError(403, "Project \"" + issuer_key + "\" may not issue credentials for \"" + target_key + "\"");
		}
		const auto target = tx.query(
		    "SELECT client_id, is_active, credential_generation FROM managed_projects WHERE key = $1 FOR UPDATE", {target_key});
		if (target.empty() || target.at(0, "is_active") != std::optional<std::string>("t")) {
			throw AppError(404, "Target project not found");
		}
		const auto prev = tx.query(
		    "SELECT client_id, client_secret_hash, client_secret_encrypted, credential_generation, " + cmd::iso("issued_at") +
		        " AS issued_at, revoked_at IS NOT NULL AS revoked "
		        "FROM project_launch_credentials "
		        "WHERE issuer_project_key = $1 AND target_project_key = $2 AND launch_id = $3::uuid LIMIT 1",
		    {issuer_key, target_key, launch_id});
		if (!prev.empty()) {
			if (prev.at(0, "revoked") == std::optional<std::string>("t")) {
				throw AppError(409, "launch credential has already been superseded");
			}
			const auto hash = prev.at(0, "client_secret_hash");
			const auto encrypted = prev.at(0, "client_secret_encrypted");
			bool matches = false;
			if (hash) {
				matches = core::bcrypt::compare(client_secret, *hash);
			} else if (encrypted) {
				// 移行前の行 (暗号化した secret だけを持つ)。鍵が無ければ Node 版と同じく失敗する (500)。
				if (!d.config.secret_key) throw std::runtime_error("CERNERE_SECRET_KEY is not set");
				std::string plain = core::secret_box::decrypt(*d.config.secret_key, *encrypted);
				matches = lapilli::crypto::constant_time_equal(plain, client_secret);
				lapilli::crypto::cleanse(plain);
			}
			if (!matches) throw AppError(409, "launch_id was already used with a different credential");
			if (!hash) {
				tx.query(
				    "UPDATE project_launch_credentials SET client_secret_hash = $4, client_secret_encrypted = NULL "
				    "WHERE issuer_project_key = $1 AND target_project_key = $2 AND launch_id = $3::uuid",
				    {issuer_key, target_key, launch_id, core::bcrypt::hash(client_secret)});
			}
			issued = LaunchIssue{*prev.at(0, "client_id"), *prev.at(0, "issued_at"), to_int(prev.at(0, "credential_generation")),
			                     true};
			return;
		}
		const std::string secret_hash = core::bcrypt::hash(client_secret);
		const std::string now = core::to_iso8601(core::now_ms());
		const std::int64_t generation = to_int(target.at(0, "credential_generation")) + 1;
		tx.query(
		    "UPDATE project_launch_credentials SET revoked_at = $2::timestamptz, client_secret_encrypted = NULL "
		    "WHERE target_project_key = $1 AND revoked_at IS NULL",
		    {target_key, now});
		tx.query(
		    "UPDATE managed_projects SET client_secret_hash = $2, credential_generation = $3, updated_at = $4::timestamptz "
		    "WHERE key = $1",
		    {target_key, secret_hash, std::to_string(generation), now});
		tx.query(
		    "INSERT INTO project_launch_credentials (id, target_project_key, issuer_project_key, launch_id, client_id, "
		    "client_secret_hash, client_secret_encrypted, credential_generation, issued_at) "
		    "VALUES ($1::uuid, $2, $3, $4::uuid, $5, $6, NULL, $7, $8::timestamptz)",
		    {random_uuid(), target_key, issuer_key, launch_id, *target.at(0, "client_id"), secret_hash, std::to_string(generation),
		     now});
		issued = LaunchIssue{*target.at(0, "client_id"), now, generation, false};
	});

	// 旧世代の /ws/project 接続を閉じる (このプロセスの分だけ。Node 版と同じ)。
	if (!issued.idempotent && d.projects) d.projects->close_before_generation(target_key, issued.generation);

	Json admin_ids = Json::array();
	for (std::size_t i = 0; i < admins.size(); ++i) admin_ids.push_back(*admins.at(i, "id"));
	Json out = Json::object();
	out["targetProjectKey"] = target_key;
	out["launchId"] = launch_id;
	out["clientId"] = issued.client_id;
	out["adminUserIds"] = std::move(admin_ids);
	out["issuedAt"] = issued.issued_at;
	out["idempotent"] = issued.idempotent;
	return out;
}

// projectLaunchCredential (http/auth-handler.ts)。
HttpReply project_launch_credential(AuthDeps& d, const Json& p, const AuthRequestCtx& ctx) {
	const auto client_id = string_field(p, "client_id");
	const auto client_secret = string_field(p, "client_secret");
	const auto target_key = string_field(p, "target_project_key");
	const auto launch_id = string_field(p, "launch_id");
	const auto target_secret = string_field(p, "target_client_secret");
	if (!truthy(client_id) || !truthy(client_secret) || !truthy(target_key) || !truthy(launch_id) || !truthy(target_secret)) {
		throw AppError(400, "client_id, client_secret, target_project_key, launch_id, and target_client_secret are required");
	}
	before_credential_check(d.sessions, "project_launch_credential", *client_id, ctx.ip);
	const auto issuer = d.db.query("SELECT key, client_secret_hash, is_active FROM managed_projects WHERE client_id = $1 LIMIT 1",
	                               {*client_id});
	if (issuer.empty() || issuer.at(0, "is_active") != std::optional<std::string>("t") ||
	    !core::bcrypt::compare(*client_secret, issuer.at(0, "client_secret_hash").value_or(""))) {
		record_credential_failure(d.sessions, "project_launch_credential", *client_id, ctx.ip);
		log_project_login_failed(client_id, "invalid launch issuer credentials", ctx);
		throw unauthorized("Invalid project credentials");
	}
	const std::string issuer_key = *issuer.at(0, "key");
	Json credential = issue_project_launch_credential(d, issuer_key, *target_key, *launch_id, *target_secret);
	log_auth_event("project.launch_credential.issued",
	               Json{{"issuerProjectKey", issuer_key}, {"targetProjectKey", *target_key}, {"launchId", *launch_id},
	                    {"idempotent", credential["idempotent"]}},
	               &ctx);
	return ok(std::move(credential), 201);
}

// ── authCode の交換 (http/composite-exchange.ts・http/auth-code-exchange-handler.ts) ─────────

AppError invalid_auth_code() { return unauthorized("Invalid or expired auth code"); }

std::string str_field(const Json& p, const char* key) { return string_field(p, key).value_or(""); }

// 記録の subject.authentication (readAuthenticationEvidence: 無ければ nullopt、壊れていれば 500)。
std::optional<Json> subject_authentication(const Json& subject) {
	const auto it = subject.find("authentication");
	if (it == subject.end() || it->is_null()) return std::nullopt;
	if (!core::jwt::is_authentication_evidence(*it)) throw std::runtime_error("stored authentication evidence is malformed");
	return *it;
}

std::optional<std::string> subject_device_id(const Json& subject) {
	const auto it = subject.find("deviceId");
	if (it == subject.end() || !it->is_string() || it->get_ref<const std::string&>().empty()) return std::nullopt;
	return it->get<std::string>();
}

// exchangeSelfCode: Cernere 自身の画面だけが、自分用の authCode を利用者のトークンに換える。
HttpReply exchange_self(AuthDeps& d, const Json& p, const AuthRequestCtx& ctx) {
	if (!is_cernere_frontend_origin(d.config, ctx.origin)) throw invalid_auth_code();
	const auto record = consume_auth_code(d.sessions.redis(), str_field(p, "code"),
	                                      AuthCodeExpectation{"cernere", "", ctx.origin, str_field(p, "code_verifier")});
	if (!record) throw invalid_auth_code();
	const Json& subject = (*record)["subject"];
	assert_user_session_current(d.db, d.config, subject);
	const std::string user_id = subject["sub"].get<std::string>();
	const auto users = d.db.query("SELECT id::text AS id, display_name, role FROM users WHERE id = $1::uuid LIMIT 1", {user_id});
	if (users.empty()) throw invalid_auth_code();
	const auto authentication = subject_authentication(subject);
	const auto device_id = subject_device_id(subject);
	const TokenPair pair = generate_token_pair(d.db, d.config, user_id, users.at(0, "role").value_or("general"), authentication,
	                                           subject["authEpoch"].get<std::int64_t>(), device_id);
	const std::string expires_at = core::to_iso8601(core::now_ms() + refresh_token_days * 24 * 60 * 60 * 1000);
	d.db.query(
	    "INSERT INTO refresh_sessions (auth_epoch, id, user_id, refresh_token, expires_at, authentication, device_id) "
	    "VALUES ($1, $2, $3, $4, $5::timestamptz, $6::jsonb, $7)",
	    {std::to_string(pair.auth_epoch), random_uuid(), user_id, hash_refresh_token(pair.refresh_token), expires_at,
	     authentication ? io::PgValue(lapilli::json::stringify(*authentication)) : io::PgValue(),
	     device_id ? io::PgValue(*device_id) : io::PgValue()});
	Json user = Json::object();
	user["id"] = user_id;
	user["displayName"] = cmd::nullable(users.at(0, "display_name"));
	user["email"] = nullptr;
	user["role"] = pair.role;
	Json body = Json::object();
	body["accessToken"] = pair.access_token;
	body["refreshToken"] = pair.refresh_token;
	body["user"] = std::move(user);
	return ok(std::move(body));
}

// handleAuthCodeExchange (POST /api/auth/code/exchange): kiosk 用の authCode だけ。refresh token は返さない。
HttpReply kiosk_code_exchange(AuthDeps& d, const std::string& body, const std::string& auth_header) {
	const ExportPrincipal principal = require_export_auth(d.db, d.config, auth_header, "auth-code:kiosk-exchange");
	if (principal.kind != "project") throw invalid_auth_code();
	const auto input = lapilli::json::try_parse(body);
	if (!input) throw AppError(400, "Invalid JSON");
	const auto code = input->is_object() && input->contains("code") ? (*input)["code"] : Json(nullptr);
	if (!code.is_string()) throw AppError(400, "code is required");
	const auto record = consume_auth_code(d.sessions.redis(), code.get<std::string>(),
	                                      AuthCodeExpectation{"kiosk", principal.project_key, "", ""});
	if (!record) throw invalid_auth_code();
	const Json& subject = (*record)["subject"];
	assert_user_session_current(d.db, d.config, subject);
	const std::string user_id = subject["sub"].get<std::string>();
	require_service_access(d.db, user_id);
	const std::string access_token = generate_access_token(d.db, d.config, user_id, subject["role"].get<std::string>(),
	                                                       subject_authentication(subject),
	                                                       subject["authEpoch"].get<std::int64_t>(), subject_device_id(subject));
	Json out = Json::object();
	out["userId"] = user_id;
	out["accessToken"] = access_token;
	out["expiresIn"] = access_token_seconds;
	HttpReply reply = ok(std::move(out));
	reply.headers.emplace_back("Pragma", "no-cache");
	return reply;
}

HttpReply logout(AuthDeps& d, const Json& p) {
	if (const auto rt = string_field(p, "refreshToken"); truthy(rt)) {
		d.db.query("DELETE FROM refresh_sessions WHERE refresh_token = $1", {hash_refresh_token(*rt)});
	}
	return ok(Json{{"message", "Logged out"}});
}

} // namespace

std::string hash_refresh_token(const std::string& token) { return lapilli::crypto::sha256_hex(token); }

void log_auth_event(const std::string& event, Json fields, const AuthRequestCtx* ctx) {
	const bool warn = event.size() >= 7 && (event.ends_with(".failed") || event.ends_with(".rejected"));
	Json record = Json::object();
	record["ts"] = core::to_iso8601(core::now_ms());
	record["level"] = warn ? "warn" : "info";
	record["event"] = event;
	for (auto it = fields.begin(); it != fields.end(); ++it) record[it.key()] = it.value();
	if (ctx) {
		if (ctx->ip) record["ip"] = *ctx->ip;
		if (!ctx->user_agent.empty()) record["userAgent"] = ctx->user_agent;
	}
	const std::string line = lapilli::json::stringify(record);
	(warn ? core::log::warn : core::log::info)("[auth] " + line);
	append_auth_log(line);
}

std::string generate_access_token(io::Database& db, const Config& config, const std::string& user_id, const std::string& role,
                                  const std::optional<Json>& authentication, std::optional<std::int64_t> auth_epoch,
                                  const std::optional<std::string>& device_id) {
	const CurrentUserState current = current_user_state(db, user_id);
	// issuedRoleMatchesCurrent: 有効な role か、アカウント自身の role のどちらかに一致すること。
	if ((auth_epoch && *auth_epoch != current.auth_epoch) || (role != current.role && role != current.own_role)) {
		throw unauthorized("Authentication changed before session issuance");
	}
	Json claims = Json::object();
	claims["sub"] = current.sub;
	claims["role"] = current.role;
	claims["authEpoch"] = current.auth_epoch;
	claims["mfaRevision"] = current.mfa_revision;
	if (device_id) claims["deviceId"] = *device_id;
	if (authentication) claims["authentication"] = *authentication;
	claims["tokenType"] = "user_access";
	assert_user_session_current(db, config, claims);
	return core::jwt::sign_hs256(claims, config.jwt_secret, core::now_ms() / 1000, access_token_seconds);
}

TokenPair generate_token_pair(io::Database& db, const Config& config, const std::string& user_id, const std::string& role,
                              const std::optional<Json>& authentication, std::optional<std::int64_t> auth_epoch,
                              const std::optional<std::string>& device_id) {
	const CurrentUserState current = current_user_state(db, user_id);
	const std::int64_t epoch = auth_epoch.value_or(current.auth_epoch);
	TokenPair pair;
	pair.access_token = generate_access_token(db, config, user_id, role, authentication, epoch, device_id);
	pair.refresh_token = random_uuid();
	pair.auth_epoch = epoch;
	pair.role = current.role;
	return pair;
}

bool is_storage_failure(const std::exception& err) {
	return dynamic_cast<const io::DbError*>(&err) != nullptr || dynamic_cast<const io::RedisError*>(&err) != nullptr;
}

ClassifiedError classify_error(const std::exception& err, bool is_development) {
	if (const auto* app = dynamic_cast<const AppError*>(&err)) {
		ClassifiedError c;
		c.status = known_status(app->status()) ? app->status() : 500;
		c.message = app->status() >= 500 && !is_development ? std::string("Internal server error") : std::string(app->what());
		c.code = app->code();
		return c;
	}
	// DB の例外は文言に SQL と params (利用者の入力) を含みうる。文言で分けずに 500 + 固定文言。
	if (is_storage_failure(err)) return {500, "Internal server error", {}};
	const std::string msg = err.what();
	const auto has = [&](const char* pattern) { return std::regex_search(msg, std::regex(pattern, std::regex::icase)); };
	if (has("Unauthorized")) return {401, msg, {}};
	if (has("Forbidden")) return {403, msg, {}};
	if (has("not found")) return {404, msg, {}};
	if (has("Rate limit")) return {429, msg, {}};
	if (has("required") || has("must be at least") || has("Registration failed") ||
	    has("Invalid (or expired )?(refresh token|MFA token|auth code)") || has("code is required")) {
		return {400, msg, {}};
	}
	return {500, is_development ? msg : std::string("Internal server error"), {}};
}

HttpReply handle_auth_route(AuthDeps& deps, const std::string& action, const std::string& body,
                            const std::string& auth_header, const AuthRequestCtx& ctx) {
	if (action.starts_with("composite-onsite/")) {
		try {
			return service::composite_onsite(deps, action.substr(17), body, auth_header, ctx);
		} catch (const AppError &) {
			throw;
		} catch (const std::exception &) {
			throw AppError(503, "Onsite verification is temporarily unavailable");
		}
	}
	if (action == "public/composite-origins") {
		// 画面が code の送り先を確かめるための一覧 (秘密ではない)。deviceProof は端末の証明を使えるか。
		const auto& ip = ctx.device_ip;
		const bool device_proof = deps.config.device_sessions_enabled && ip && *ip != "::1" && !ip->starts_with("127.");
		try {
			Json origins = Json::array();
			for (const auto& r : deps.db.query("SELECT key,schema_definition FROM managed_projects WHERE is_active ORDER BY key").rows) {
				for (auto& origin : declared_composite_origins(cmd::parse_jsonb(r[1]), *r[0], deps.config.is_development)) {
					if (std::find(origins.begin(), origins.end(), origin) == origins.end()) origins.push_back(std::move(origin));
				}
			}
			return ok(Json{{"origins", std::move(origins)}, {"deviceProof", device_proof}});
		} catch (const std::exception&) {
			throw AppError(503, "Composite policy unavailable");
		}
	}
	if (action == "admin/schema-export") {
		require_export_auth(deps.db, deps.config, auth_header, "project-schema:read");
		auto key = lapilli::url::query_get(lapilli::url::parse_query(ctx.query), "key").value_or("");
		if (key.contains('\0')) throw AppError(404, "Project not found");
		// Only definition metadata. Never query any project_data_* table.
		const std::string select = "SELECT key,name,description,schema_definition FROM managed_projects WHERE ";
		auto rows = key.empty() ? deps.db.query(select + "is_active") : deps.db.query(select + "key=$1", {key});
		if (!key.empty() && rows.empty()) throw AppError(404, "Project not found");
		auto projects = Json::array();
		for (const auto &r : rows.rows)
			projects.push_back(Json{{"key", *r[0]}, {"name", *r[1]}, {"description", *r[2]},
			                        {"schemaDefinition", cmd::parse_jsonb(r[3])}});
		return ok(Json{{"projects", projects}});
	}
	if (action == "consent/ticket" || action == "consent/decide") return consent_route(deps, action, body, auth_header, ctx);
	if (action == "link") return oauth_link::start(deps, parse_body(body), auth_header, ctx);
	if (action == "unlink") return unlink_provider(deps, parse_body(body), auth_header, ctx);
	if (action == "exchange") return service::exchange(deps, parse_body(body), auth_header);
	if (action == "composite-session-code") return service::session_code(deps, parse_body(body), auth_header);
	if (action == "service-connect/about") return connect::about(deps);
	if (action == "service-connect/redeem") return connect::redeem(deps, parse_body(body), ctx);
	if (action.starts_with("service/")) return service::authority(deps, action.substr(8), body, auth_header);
	if (action.starts_with("venue/")) return venue_route(deps, action.substr(6), body, auth_header, ctx);
	if (action.starts_with("kiosk/")) return kiosk_route(deps, action.substr(6), body, auth_header, ctx);
	if (action.starts_with("identity/")) return identity::route(deps, action.substr(9), body, auth_header, ctx.query);
	if (action.starts_with("federation/")) return federation_route(deps, action.substr(11), body, auth_header, ctx);
	if (action.starts_with("device/")) return browser_device::route(deps, action.substr(7), auth_header, ctx);
	if (action.starts_with("composite/")) {
		if (action == "composite/login" || action == "composite/register") return retired_login_result("password");
		if (action == "composite/mfa-verify") return retired_login_result("mfa");
		throw AppError(404, "Unknown composite action: " + action.substr(10));
	}
	if (action.starts_with("action/") || action.starts_with("passkey/")) return passkey_route(deps, action, body, auth_header, ctx);
	if (action == "register") return retired_login_result("password");
	if (action == "login") return client_credential_login(deps, parse_body(body), ctx);
	if (action == "refresh") return refresh(deps, parse_body(body));
	if (action == "logout") return logout(deps, parse_body(body));
	if (action == "verify") return verify(deps, parse_body(body), ctx);
	if (action == "me") return me(deps, auth_header);
	if (action == "service-token") return service_token(deps, parse_body(body), ctx);
	if (action == "project-token") return project_user_token(deps, parse_body(body), auth_header);
	if (action == "exchange/self") return exchange_self(deps, parse_body(body), ctx);
	if (action == "code/exchange") return kiosk_code_exchange(deps, body, auth_header);
	if (action == "project-launch-credential") return project_launch_credential(deps, parse_body(body), ctx);
	return ok(Json{{"error", "Unknown auth action: " + action}}, 404);
}

HttpReply run_auth_route(AuthDeps& deps, const std::string& action, const std::string& body, const std::string& auth_header,
                         const AuthRequestCtx& ctx) {
	try {
		return handle_auth_route(deps, action, body, auth_header, ctx);
	} catch (const std::exception& err) {
		const ClassifiedError c = classify_error(err, deps.config.is_development);
		if (c.status == 500) core::log::error("[http] auth/" + action + " 500: " + err.what());
		Json out = Json::object();
		out["error"] = c.message;
		if (!c.code.empty()) out["code"] = c.code;
		return ok(std::move(out), c.status);
	}
}

HttpReply run_me_get(AuthDeps& deps, const std::string& auth_header) {
	try {
		return me(deps, auth_header);
	} catch (const std::exception& err) {
		// GET /api/auth/me は失敗をすべて 401 + 文言で返す (Node 版と同じ)。DB / Redis の障害だけは文言を出さずに 500。
		if (dynamic_cast<const io::DbError*>(&err) != nullptr || dynamic_cast<const io::RedisError*>(&err) != nullptr) {
			core::log::error(std::string("[http] GET auth/me 500: ") + err.what());
			return ok(Json{{"error", "Internal server error"}}, 500);
		}
		return ok(Json{{"error", std::string(err.what())}}, 401);
	}
}

Json public_keys_body(const Config& config) {
	Json body = Json::object();
	body["keys"] = core::paseto::public_keys_json(config.paseto);
	return body;
}

} // namespace cr::app

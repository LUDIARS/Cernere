// Domain: mcp-oauth
// @spec サービス別 MCP OAuth
#include "app/mcp.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "app/command_util.hpp"
#include "app/device_proof.hpp"
#include "app/federation.hpp"
#include "app/input_uuid.hpp"
#include "core/bcrypt.hpp"
#include "core/integer.hpp"
#include "core/log.hpp"
#include "core/mcp_challenge.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"

namespace cr::app::mcp {

namespace {

namespace crypto = lapilli::crypto;

OAuthError invalid_grant() { return {"invalid_grant", "MCP grant is invalid, expired, or revoked"}; }

// ── 列の読み書き ────────────────────────────────────────────

std::string epoch_ms(const std::string& column) { return "floor(extract(epoch FROM " + column + ") * 1000)::bigint"; }

// text[] は JSON の配列として読み書きする (配列リテラルの引用を自前で扱わない)。
const std::string text_array_param = "::jsonb))";
std::string text_array(int param) { return "ARRAY(SELECT jsonb_array_elements_text($" + std::to_string(param) + text_array_param; }

const std::string connector_columns =
    "c.connector_id::text AS connector_id, c.project_key, c.resource, c.client_id, to_json(c.allowed_permissions) AS allowed_permissions, "
    "c.require_device_challenge, c.access_token_ttl_sec, c.refresh_token_ttl_sec, c.is_active";

Connector connector_from(const io::PgRows& rows, std::size_t row) {
	const auto text = [&](const char* column) { return rows.at(row, column).value(); };
	Connector c;
	c.id = text("connector_id");
	c.project_key = text("project_key");
	c.resource = text("resource");
	c.client_id = rows.at(row, "client_id");
	c.allowed_permissions = oidc::string_list(cmd::parse_jsonb(rows.at(row, "allowed_permissions")));
	c.require_device_challenge = text("require_device_challenge") == "t";
	c.active = text("is_active") == "t";
	c.access_ttl = core::require_integer<std::int64_t>(text("access_token_ttl_sec"));
	c.refresh_ttl = core::require_integer<std::int64_t>(text("refresh_token_ttl_sec"));
	return c;
}

Json connector_json(const Connector& c) {
	Json out = Json::object();
	out["connectorId"] = c.id;
	out["projectKey"] = c.project_key;
	out["resource"] = c.resource;
	out["clientId"] = cmd::nullable(c.client_id);
	out["allowedPermissions"] = c.allowed_permissions;
	out["requireDeviceChallenge"] = c.require_device_challenge;
	out["accessTokenTtlSec"] = c.access_ttl;
	out["refreshTokenTtlSec"] = c.refresh_ttl;
	out["isActive"] = c.active;
	return out;
}

struct Grant {
	std::string id, client_id, user_id, subject, access_hash;
	Binding binding;
	Strings permissions;
	std::int64_t auth_epoch = 0;
	std::optional<std::string> device_id;
	bool require_device_challenge = true;
	std::int64_t expires_at = 0; // ms
	bool revoked = false;
};

std::string grant_columns() {
	return "g.grant_id::text AS grant_id, g.connector_id::text AS connector_id, g.client_id, g.user_id::text AS user_id, "
	       "g.subject::text AS subject, g.project_key, g.resource, to_json(g.permissions) AS permissions, g.auth_epoch, "
	       "g.device_id::text AS device_id, g.require_device_challenge, g.access_token_hash, g.revoked_at IS NOT NULL AS revoked, " +
	       epoch_ms("g.expires_at") + " AS expires_at";
}

std::optional<Grant> grant_from(const io::PgRows& rows) {
	if (rows.empty()) return std::nullopt;
	const auto text = [&rows](const char* column) { return rows.at(0, column).value(); };
	Grant g;
	g.id = text("grant_id");
	g.client_id = text("client_id");
	g.user_id = text("user_id");
	g.subject = text("subject");
	g.access_hash = text("access_token_hash");
	g.binding = {text("connector_id"), text("project_key"), text("resource")};
	g.permissions = oidc::string_list(cmd::parse_jsonb(rows.at(0, "permissions")));
	g.auth_epoch = core::require_integer<std::int64_t>(text("auth_epoch"));
	g.device_id = rows.at(0, "device_id");
	g.require_device_challenge = text("require_device_challenge") == "t";
	g.expires_at = core::require_integer<std::int64_t>(text("expires_at"));
	g.revoked = text("revoked") == "t";
	return g;
}

struct RefreshToken {
	std::int64_t expires_at = 0; // ms
	bool used = false;
};

std::optional<RefreshToken> read_refresh(io::Database& db, const std::string& hash) {
	const auto rows = db.query("SELECT " + epoch_ms("expires_at") + ", used_at IS NOT NULL FROM mcp_refresh_tokens WHERE token_hash = $1", {hash});
	if (rows.empty()) return std::nullopt;
	return RefreshToken{core::require_integer<std::int64_t>(rows.rows[0][0].value()), rows.rows[0][1] == io::PgValue("t")};
}

/** findRefresh の grant の側。別の client の token なら nullopt。 */
std::optional<Grant> grant_of_refresh(io::Database& db, const std::string& hash, const std::string& client_id) {
	return grant_from(db.query("SELECT " + grant_columns() + " FROM mcp_refresh_tokens t JOIN mcp_grants g ON g.grant_id = t.grant_id "
	                               "WHERE t.token_hash = $1 AND g.client_id = $2",
	                           {hash, client_id}));
}

std::optional<Grant> grant_of_access(io::Database& db, const std::string& hash) {
	return grant_from(db.query("SELECT " + grant_columns() + " FROM mcp_grants g WHERE g.access_token_hash = $1", {hash}));
}

// ── token ───────────────────────────────────────────────────

// JWT の署名とも、用途どうしでも鍵を分ける。
std::string keyed_hash(const Config& config, std::string_view kind, std::string_view value) {
	return crypto::hmac_sha256_hex(crypto::hmac_sha256(config.jwt_secret, "cernere/mcp/oauth/v1/" + std::string(kind)), value);
}

bool is_token_body(std::string_view text) {
	return text.size() == 43 && std::ranges::all_of(text, [](char c) {
		       return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
	       });
}

constexpr std::string_view access_prefix = "crma_", refresh_prefix = "crmr_", response_prefix = "cernere-mcp-refresh:";

std::optional<std::string> token_hash(const Config& config, const std::optional<std::string>& token, bool access) {
	const auto prefix = access ? access_prefix : refresh_prefix;
	if (!token || !token->starts_with(prefix) || !is_token_body(std::string_view(*token).substr(prefix.size()))) return std::nullopt;
	return keyed_hash(config, access ? "access" : "refresh", *token);
}

std::string random_token(std::string_view prefix) { return std::string(prefix) + crypto::base64url_encode(crypto::random_bytes(32)); }

std::string access_key(const std::string& hash) { return "mcp:oauth:access:" + hash; }

struct TokenPair {
	std::string access, refresh, access_hash, refresh_hash;
};
TokenPair new_pair(const Config& config) {
	TokenPair p{random_token(access_prefix), random_token(refresh_prefix), {}, {}};
	p.access_hash = keyed_hash(config, "access", p.access);
	p.refresh_hash = keyed_hash(config, "refresh", p.refresh);
	return p;
}

std::string joined(const Strings& items) {
	std::string out;
	for (const auto& item : items) out += (out.empty() ? "" : " ") + item;
	return out;
}

std::int64_t access_lifetime(const Connector& c) { return std::min(c.access_ttl, c.refresh_ttl); }

Json persist_pair(io::Database& tx, io::Redis& redis, const TokenPair& pair, const std::string& grant_id, std::int64_t now_ms,
                  const Connector& connector, const Strings& permissions) {
	const std::int64_t ttl = access_lifetime(connector);
	tx.query("INSERT INTO mcp_refresh_tokens (grant_id, token_hash, expires_at) VALUES ($1, $2, $3)",
	         {grant_id, pair.refresh_hash, core::to_iso8601(now_ms + connector.refresh_ttl * 1000)});
	// commit に失敗して Redis にだけ残っても、DB の現行の hash と合わないので通らない。
	redis.set_ex(access_key(pair.access_hash), lapilli::json::stringify(Json{{"iat", now_ms / 1000}, {"exp", now_ms / 1000 + ttl}}), ttl);
	Json out = Json::object();
	out["access_token"] = pair.access;
	out["refresh_token"] = pair.refresh;
	out["token_type"] = "Bearer";
	out["expires_in"] = ttl;
	out["scope"] = joined(permissions);
	return out;
}

struct AccessTimes {
	std::int64_t iat = 0, exp = 0;
};
std::optional<AccessTimes> read_access(io::Redis& redis, const std::string& hash) {
	const auto raw = redis.get(access_key(hash));
	if (!raw) return std::nullopt;
	const auto record = lapilli::json::try_parse(*raw);
	if (!record || !record->is_object()) return std::nullopt;
	const Json *iat = cmd::field(*record, "iat"), *exp = cmd::field(*record, "exp");
	if (iat == nullptr || exp == nullptr || !iat->is_number_integer() || !exp->is_number_integer()) return std::nullopt;
	const AccessTimes times{iat->get<std::int64_t>(), exp->get<std::int64_t>()};
	return times.exp > core::now_ms() / 1000 ? std::optional(times) : std::nullopt;
}

/** DB ですでに無効なので、Redis の後始末は失敗しても続ける (鍵は期限で消える)。 */
void remove_access(io::Redis& redis, const std::string& hash) noexcept {
	try {
		redis.del({access_key(hash)});
	} catch (const std::exception&) {
		core::log::warn("[mcp] access cleanup deferred");
	}
}

/** revokeMcpGrant。失効させた access token の hash。すでに失効していたら nullopt。 */
std::optional<std::string> revoke_grant(io::Database& db, const std::string& grant_id) {
	const auto rows =
	    db.query("UPDATE mcp_grants SET revoked_at = now() WHERE grant_id = $1 AND revoked_at IS NULL RETURNING access_token_hash", {grant_id});
	return rows.empty() ? std::nullopt : rows.rows[0][0];
}

// ── grant の今の状態 ────────────────────────────────────────

struct CurrentGrant {
	Connector connector;
	ServiceIdentity identity;
};

std::optional<CurrentGrant> current_grant(io::Database& db, const Config& config, const Grant& grant) {
	if (grant.revoked || grant.expires_at <= core::now_ms()) return std::nullopt;
	auto connector = current_connector(db, grant.binding, grant.client_id);
	if (!connector) return std::nullopt;
	const auto client = oidc::find_client(db, grant.client_id);
	if (!client || !client->active) return std::nullopt;
	try {
		if (current_user_state(db, grant.user_id).auth_epoch != grant.auth_epoch) return std::nullopt;
		if (require_service_access(db, grant.user_id).subject != grant.subject) return std::nullopt;
		auto identity = load_service_identity(db, grant.user_id);
		if (!identity || identity->subject != grant.subject) return std::nullopt;
		if (grant.device_id && !read_device(db, config, *grant.device_id, grant.user_id, grant.binding.project_key, grant.auth_epoch)) {
			return std::nullopt;
		}
		return CurrentGrant{std::move(*connector), std::move(*identity)};
	} catch (const AppError&) {
		return std::nullopt; // 利用者が使えなくなった。DB の障害 (io::DbError) はそのまま投げる。
	}
}

// ── refresh の端末確認 ──────────────────────────────────────

std::string challenge_key(const std::string& id) { return "mcp:oauth:challenge:" + id; }

std::string challenge_digest(const Config& config, const std::string& refresh_hash, const std::string& device_id,
                             const std::string& client_id, const std::string& public_key, const std::string& response) {
	return keyed_hash(config, "challenge", lapilli::json::stringify(Json::array({refresh_hash, device_id, client_id, public_key, response})));
}

bool consume_challenge(Context& ctx, const TokenParams& params, const std::string& refresh_hash, const std::string& client_id,
                       const std::string& public_key) {
	if (!is_token_body(*params.challenge_id)) return false;
	const auto stored = ctx.redis.getdel(challenge_key(*params.challenge_id));
	const std::string_view response = *params.challenge_response;
	if (!stored || !response.starts_with(response_prefix) || !is_token_body(response.substr(response_prefix.size()))) return false;
	return crypto::constant_time_equal(*stored,
	                                   challenge_digest(ctx.config, refresh_hash, *params.device_id, client_id, public_key, *params.challenge_response));
}

bool present(const std::optional<std::string>& value) { return value && !value->empty(); }

struct Rotation {
	std::optional<Json> result;           // 無ければ使い終わった token の再使用
	std::optional<std::string> cleanup;   // Redis から消す access token の hash
};

Rotation rotate(Context& ctx, io::Database& tx, const std::string& hash, const std::string& client_id, const TokenParams& params) {
	const auto found = grant_of_refresh(tx, hash, client_id);
	if (!found) throw invalid_grant();
	// grant を確保してから token を読み直す (並行する交換が再使用を隠せないように)。
	const auto grant = grant_from(tx.query("SELECT " + grant_columns() + " FROM mcp_grants g WHERE g.grant_id = $1 FOR UPDATE", {found->id}));
	const auto token = read_refresh(tx, hash);
	if (!grant || !token || grant->revoked) throw invalid_grant();
	if (token->used) return {std::nullopt, revoke_grant(tx, grant->id)};
	if (token->expires_at <= core::now_ms()) throw invalid_grant();
	if (params.resource && *params.resource != grant->binding.resource) {
		throw OAuthError("invalid_target", "resource does not match the refresh token");
	}
	const auto current = current_grant(tx, ctx.config, *grant);
	if (!current) throw invalid_grant();
	const auto& connector = current->connector;
	const bool challenge = grant->require_device_challenge || connector.require_device_challenge;
	auto device_id = grant->device_id;
	if (device_id || challenge) {
		if (!present(params.device_id) || !present(params.challenge_id) || !present(params.challenge_response)) {
			throw OAuthError("device_challenge_required", "Complete a device refresh challenge before exchanging this token");
		}
		if (!is_input_uuid(*params.device_id) || (device_id && *device_id != *params.device_id)) throw invalid_grant();
		const auto key = read_device(tx, ctx.config, *params.device_id, grant->user_id, grant->binding.project_key, grant->auth_epoch);
		if (!key || !consume_challenge(ctx, params, hash, client_id, *key)) throw invalid_grant();
		device_id = params.device_id;
	}
	const auto permissions = oidc::effective_permissions(grant->permissions, connector.allowed_permissions, grant->permissions);
	if (permissions.empty()) throw OAuthError("invalid_scope", "No MCP permissions are currently authorized");

	const auto pair = new_pair(ctx.config);
	const std::int64_t now = core::now_ms();
	tx.query("UPDATE mcp_refresh_tokens SET used_at = $2 WHERE token_hash = $1", {hash, core::to_iso8601(now)});
	tx.query("UPDATE mcp_grants SET permissions = " + text_array(2) + ", device_id = $3, access_token_hash = $4, expires_at = $5, "
	             "require_device_challenge = $6 WHERE grant_id = $1",
	         {grant->id, Json(permissions).dump(), device_id, pair.access_hash, core::to_iso8601(now + connector.refresh_ttl * 1000),
	          challenge ? "true" : "false"});
	return {persist_pair(tx, ctx.redis, pair, grant->id, now, connector, permissions), grant->access_hash};
}

// ── 入力の検査 (zod の schema に当たるもの) ─────────────────

[[noreturn]] void invalid_input(const char* what) { throw AppError(400, std::string("Invalid ") + what); }

std::string bounded_text(const Json& p, const char* key, std::size_t max) {
	const Json* value = cmd::field(p, key);
	if (value == nullptr || !value->is_string()) invalid_input(key);
	auto text = value->get<std::string>();
	if (text.empty() || lapilli::text::js_length(text) > max) invalid_input(key);
	return text;
}

std::string uuid_field(const Json& p, const char* key) {
	const Json* value = cmd::field(p, key);
	if (value == nullptr || !value->is_string() || !is_input_uuid(value->get_ref<const std::string&>())) invalid_input(key);
	return value->get<std::string>();
}

bool bool_field(const Json& p, const char* key, std::optional<bool> fallback) {
	const Json* value = cmd::field(p, key);
	if (value == nullptr && fallback) return *fallback;
	if (value == nullptr || !value->is_boolean()) invalid_input(key);
	return value->get<bool>();
}

std::int64_t ttl_field(const Json& p, const char* key, std::int64_t max) {
	const Json* value = cmd::field(p, key);
	if (value == nullptr) return max;
	const double n = value->is_number() ? lapilli::json::js_number_value(*value) : 0;
	if (!(n >= 1 && n <= static_cast<double>(max)) || n != static_cast<double>(static_cast<std::int64_t>(n))) invalid_input(key);
	return static_cast<std::int64_t>(n);
}

Strings permissions_field(const Json& p) {
	const Json* value = cmd::field(p, "allowed_permissions");
	if (value == nullptr || !value->is_array() || value->size() > 100) invalid_input("allowed_permissions");
	Strings out;
	for (const auto& item : *value) {
		if (!item.is_string() || item.get_ref<const std::string&>().size() > 128 || !oidc::is_mcp_permission(item.get_ref<const std::string&>())) {
			invalid_input("allowed_permissions");
		}
		if (!oidc::contains(out, item.get_ref<const std::string&>())) out.push_back(item.get<std::string>());
	}
	return out;
}

// ── /auth モジュール ────────────────────────────────────────

Json create_connector(CommandContext& ctx, const Json& p) {
	const auto project = bounded_text(p, "project_key", 128);
	const auto resource = bounded_text(p, "resource", 2048);
	if (!oidc::is_mcp_resource(resource)) invalid_input("resource");
	const Json* raw_client = cmd::field(p, "client_id");
	const io::PgValue client = raw_client == nullptr || raw_client->is_null() ? io::PgValue() : bounded_text(p, "client_id", 128);
	const auto permissions = permissions_field(p);
	const bool challenge = bool_field(p, "require_device_challenge", true);
	const auto access_ttl = ttl_field(p, "access_token_ttl_sec", oidc::mcp_access_ttl);
	const auto refresh_ttl = ttl_field(p, "refresh_token_ttl_sec", oidc::mcp_refresh_ttl);
	const bool active = bool_field(p, "is_active", true);
	if (ctx.db.query("SELECT 1 FROM managed_projects WHERE key = $1 AND is_active", {project}).empty()) {
		throw AppError(404, "Active project not found");
	}
	if (client) {
		const auto found = oidc::find_client(ctx.db, *client);
		if (!found || !found->active) throw AppError(404, "Active OIDC client not found");
	}
	const auto rows = ctx.db.query("INSERT INTO mcp_connectors AS c (project_key, resource, client_id, allowed_permissions, require_device_challenge, "
	                               "access_token_ttl_sec, refresh_token_ttl_sec, is_active) VALUES ($1, $2, $3, " +
	                                   text_array(4) + ", $5, $6, $7, $8) ON CONFLICT DO NOTHING RETURNING " + connector_columns,
	                               {project, resource, client, Json(permissions).dump(), challenge ? "true" : "false", std::to_string(access_ttl),
	                                std::to_string(refresh_ttl), active ? "true" : "false"});
	if (rows.empty()) throw AppError(409, "An MCP connector already owns this resource and client", "mcp_connector_exists");
	return connector_json(connector_from(rows, 0));
}

Json list_connectors(CommandContext& ctx, const Json&) {
	const auto rows = ctx.db.query("SELECT " + connector_columns + " FROM mcp_connectors c ORDER BY c.project_key, c.resource");
	Json out = Json::array();
	for (std::size_t i = 0; i < rows.size(); ++i) out.push_back(connector_json(connector_from(rows, i)));
	return out;
}

Json updated_connector(const io::PgRows& rows) {
	if (rows.empty()) throw AppError(404, "MCP connector not found");
	return connector_json(connector_from(rows, 0));
}

Json update_permissions(CommandContext& ctx, const Json& p) {
	const auto id = uuid_field(p, "connector_id");
	const auto permissions = permissions_field(p);
	return updated_connector(ctx.db.query("UPDATE mcp_connectors AS c SET allowed_permissions = " + text_array(2) +
	                                          " WHERE c.connector_id = $1 RETURNING " + connector_columns,
	                                      {id, Json(permissions).dump()}));
}

void remove_all_access(io::Redis& redis, const io::PgRows& rows) {
	for (const auto& row : rows.rows) remove_access(redis, row[0].value());
}

Json set_active(CommandContext& ctx, const Json& p) {
	const auto id = uuid_field(p, "connector_id");
	const bool active = bool_field(p, "is_active", std::nullopt);
	Json result;
	io::PgRows revoked;
	ctx.db.transaction([&](io::Database& tx) {
		result = updated_connector(tx.query("UPDATE mcp_connectors AS c SET is_active = $2 WHERE c.connector_id = $1 RETURNING " + connector_columns,
		                                    {id, active ? "true" : "false"}));
		if (!active) {
			revoked = tx.query("UPDATE mcp_grants SET revoked_at = now() WHERE connector_id = $1 AND revoked_at IS NULL RETURNING access_token_hash", {id});
		}
	});
	remove_all_access(ctx.sessions.redis(), revoked);
	return result;
}

/** 対象の利用者。本人以外は管理者だけ。 */
std::string grant_owner(CommandContext& ctx, const Json& p) {
	const std::string owner = cmd::field(p, "user_id") == nullptr ? ctx.user_id : uuid_field(p, "user_id");
	if (owner != ctx.user_id && !is_effective_admin(ctx.db, ctx.user_id)) throw AppError(403, "System admin required");
	return owner;
}

Json list_grants(CommandContext& ctx, const Json& p) {
	const auto rows = ctx.db.query("SELECT grant_id, project_key, resource, connector_id, client_id, device_id, to_json(permissions), " +
	                                   cmd::iso("created_at") + ", " + cmd::iso("expires_at") + ", " + cmd::iso("revoked_at") +
	                                   " FROM mcp_grants WHERE user_id = $1 ORDER BY mcp_grants.created_at DESC",
	                               {grant_owner(ctx, p)});
	Json out = Json::array();
	for (const auto& row : rows.rows) {
		Json item = Json::object();
		std::size_t column = 0;
		for (const char* key : {"grantId", "projectKey", "resource", "connectorId", "clientId", "deviceId"}) item[key] = cmd::nullable(row[column++]);
		item["permissions"] = cmd::parse_jsonb(row[column++]);
		for (const char* key : {"createdAt", "expiresAt", "revokedAt"}) item[key] = cmd::nullable(row[column++]);
		out.push_back(std::move(item));
	}
	return out;
}

Json revoke_user_grant(CommandContext& ctx, const Json& p) {
	const auto owner = grant_owner(ctx, p);
	const auto id = uuid_field(p, "grant_id");
	if (ctx.db.query("SELECT 1 FROM mcp_grants WHERE grant_id = $1 AND user_id = $2", {id, owner}).empty()) {
		throw AppError(404, "MCP grant not found");
	}
	if (const auto hash = revoke_grant(ctx.db, id)) remove_access(ctx.sessions.redis(), *hash);
	return Json{{"revoked", true}};
}

Json register_device(CommandContext& ctx, const Json& p) {
	const Json* key = cmd::field(p, "public_key");
	if (key == nullptr || !key->is_string()) invalid_input("public_key");
	device_proof::validate_key(key->get<std::string>());
	const auto rows = ctx.db.query("INSERT INTO mcp_device_keys (user_id, public_key, auth_epoch) VALUES ($1, $2, $3) RETURNING device_id",
	                               {ctx.user_id, key->get<std::string>(), std::to_string(current_user_state(ctx.db, ctx.user_id).auth_epoch)});
	return Json{{"device_id", rows.rows[0][0].value()}};
}

Json revoke_device(CommandContext& ctx, const Json& p) {
	const auto id = uuid_field(p, "device_id");
	io::PgRows revoked;
	ctx.db.transaction([&](io::Database& tx) {
		if (tx.query("UPDATE mcp_device_keys SET revoked_at = now() WHERE device_id = $1 AND user_id = $2 AND revoked_at IS NULL RETURNING device_id",
		             {id, ctx.user_id})
		        .empty()) {
			return;
		}
		revoked = tx.query("UPDATE mcp_grants SET revoked_at = now() WHERE device_id = $1 AND user_id = $2 AND revoked_at IS NULL "
		                   "RETURNING access_token_hash",
		                   {id, ctx.user_id});
	});
	remove_all_access(ctx.sessions.redis(), revoked);
	return Json{{"revoked", true}};
}

Json list_devices(CommandContext& ctx, const Json&) {
	const auto rows = ctx.db.query("SELECT device_id, " + cmd::iso("created_at") + ", " + cmd::iso("revoked_at") +
	                                   " FROM mcp_device_keys WHERE user_id = $1 ORDER BY mcp_device_keys.created_at",
	                               {ctx.user_id});
	Json out = Json::array();
	for (const auto& row : rows.rows) {
		out.push_back(Json{{"device_id", *row[0]}, {"created_at", cmd::nullable(row[1])}, {"revoked_at", cmd::nullable(row[2])}});
	}
	return out;
}

} // namespace

std::optional<Connector> select_connector(io::Database& db, const std::string& client_id, const std::string& resource,
                                          const std::optional<std::string>& project_key) {
	if (!oidc::is_mcp_resource(resource)) return std::nullopt;
	const auto rows = db.query("SELECT " + connector_columns +
	                               ", p.is_active AS project_active FROM mcp_connectors c JOIN managed_projects p ON p.key = c.project_key "
	                               "WHERE c.resource = $1 AND (c.client_id = $2 OR c.client_id IS NULL) ORDER BY c.client_id IS NULL LIMIT 1",
	                           {resource, client_id});
	if (rows.empty() || rows.at(0, "project_active") != io::PgValue("t")) return std::nullopt;
	auto connector = connector_from(rows, 0);
	if (!connector.active || (project_key && *project_key != connector.project_key)) return std::nullopt;
	return connector;
}

std::optional<Connector> current_connector(io::Database& db, const Binding& binding, const std::string& client_id) {
	const auto rows = db.query("SELECT " + connector_columns +
	                               " FROM mcp_connectors c JOIN managed_projects p ON p.key = c.project_key WHERE c.connector_id = $1 AND "
	                               "c.project_key = $2 AND c.resource = $3 AND c.is_active AND p.is_active AND (c.client_id = $4 OR c.client_id IS NULL)",
	                           {binding.connector_id, binding.project_key, binding.resource, client_id});
	if (rows.empty()) return std::nullopt;
	return connector_from(rows, 0);
}

std::optional<std::string> read_device(io::Database& db, const Config& config, const std::string& device_id, const std::string& user_id,
                                       const std::string& project_key, std::int64_t auth_epoch) {
	const auto own = db.query("SELECT public_key FROM mcp_device_keys WHERE device_id = $1 AND user_id = $2 AND auth_epoch = $3 AND revoked_at IS NULL",
	                          {device_id, user_id, std::to_string(auth_epoch)});
	if (!own.empty()) return own.rows[0][0];
	// サービスの端末確認 (composite の device proof) で登録済みの端末も使える。
	const auto rows = db.query("SELECT proof_public_key, authentication, auth_epoch FROM device_credentials "
	                           "WHERE id = $1 AND user_id = $2 AND proof_project = $3 AND revoked_at IS NULL",
	                           {device_id, user_id, project_key});
	if (rows.empty() || !rows.rows[0][0] || core::require_integer<std::int64_t>(rows.rows[0][2].value()) != auth_epoch) return std::nullopt;
	const Json authentication = cmd::parse_jsonb(rows.rows[0][1]);
	if (authentication.is_null()) return std::nullopt;
	try {
		const auto state = current_user_state(db, user_id);
		Json claims = Json::object();
		claims["sub"] = state.sub;
		claims["role"] = state.role;
		claims["authEpoch"] = auth_epoch;
		claims["mfaRevision"] = state.mfa_revision;
		claims["deviceId"] = device_id;
		claims["authentication"] = authentication;
		assert_user_session_current(db, config, claims, project_key);
	} catch (const AppError&) {
		return std::nullopt;
	}
	return rows.rows[0][0];
}

Json issue_tokens(Context& ctx, const Json& code, const TokenParams& params) {
	const Json* mcp = cmd::field(code, "mcp");
	if (mcp == nullptr || (params.resource && *params.resource != cmd::require_str(*mcp, "resource"))) {
		throw OAuthError("invalid_target", "resource does not match the authorization code");
	}
	const Binding binding{cmd::require_str(*mcp, "connectorId"), cmd::require_str(*mcp, "projectKey"), cmd::require_str(*mcp, "resource")};
	const std::string user_id = cmd::require_str(code, "userId"), client_id = cmd::require_str(code, "clientId");
	const Json* bound = cmd::field(*mcp, "deviceId");
	const std::optional<std::string> bound_device = bound != nullptr && bound->is_string() ? std::optional(bound->get<std::string>()) : std::nullopt;
	Json result;
	ctx.db.transaction([&](io::Database& tx) {
		// 管理者による connector の停止と、最初の発行を直列にする。
		tx.query("SELECT 1 FROM mcp_connectors WHERE connector_id = $1 FOR SHARE", {binding.connector_id});
		const auto connector = current_connector(tx, binding, client_id);
		if (!connector) throw invalid_grant();
		const auto state = current_user_state(tx, user_id);
		const Json* epoch = cmd::field(code.at("authorization"), "authEpoch");
		const std::int64_t authorized_epoch = epoch == nullptr ? 0 : static_cast<std::int64_t>(lapilli::json::js_number_value(*epoch));
		if (state.auth_epoch != authorized_epoch) throw invalid_grant();
		const auto subject = require_service_access(tx, user_id).subject;
		if (subject != cmd::require_str(*mcp, "subject")) throw invalid_grant();
		const auto device_id = params.device_id ? params.device_id : bound_device;
		if (device_id && (!is_input_uuid(*device_id) || (bound_device && *bound_device != *device_id) ||
		                  !read_device(tx, ctx.config, *device_id, user_id, binding.project_key, state.auth_epoch))) {
			throw invalid_grant();
		}
		const auto scope = oidc::string_list(code.at("scope"));
		const auto permissions = oidc::effective_permissions(scope, connector->allowed_permissions, scope);
		if (permissions.empty()) throw OAuthError("invalid_scope", "No MCP permissions are currently authorized");

		const auto pair = new_pair(ctx.config);
		const std::int64_t now = core::now_ms();
		const auto rows = tx.query(
		    "INSERT INTO mcp_grants (connector_id, project_key, resource, client_id, user_id, subject, auth_epoch, device_id, permissions, "
		    "require_device_challenge, access_token_hash, expires_at) VALUES ($1, $2, $3, $4, $5, $6, $7, $8, " +
		        text_array(9) + ", $10, $11, $12) RETURNING grant_id",
		    {binding.connector_id, binding.project_key, binding.resource, client_id, user_id, subject, std::to_string(state.auth_epoch), device_id,
		     Json(permissions).dump(), connector->require_device_challenge ? "true" : "false", pair.access_hash,
		     core::to_iso8601(now + connector->refresh_ttl * 1000)});
		result = persist_pair(tx, ctx.redis, pair, rows.rows[0][0].value(), now, *connector, permissions);
	});
	return result;
}

Json rotate_tokens(Context& ctx, const std::string& client_id, const TokenParams& params) {
	const auto hash = token_hash(ctx.config, params.refresh_token, false);
	if (!hash) throw invalid_grant();
	Rotation outcome;
	// 再使用を見つけたときの失効は commit してから断る。
	ctx.db.transaction([&](io::Database& tx) { outcome = rotate(ctx, tx, *hash, client_id, params); });
	if (outcome.cleanup) remove_access(ctx.redis, *outcome.cleanup);
	if (!outcome.result) throw invalid_grant();
	return std::move(*outcome.result);
}

Json register_dynamic_client(Context& ctx, const Json& fields) {
	const Json* uris = cmd::field(fields, "redirect_uris");
	if (uris == nullptr || !uris->is_array() || uris->empty() || uris->size() > 10 || !std::ranges::all_of(*uris, [&ctx](const Json& uri) {
		    return uri.is_string() && oidc::allowed_dcr_redirect(uri.get<std::string>(), ctx.config.mcp_dcr_hosts);
	    })) {
		throw OAuthError("invalid_redirect_uri", "Every redirect_uri must match the configured host and transport policy");
	}
	const auto reject = [] {
		return OAuthError("invalid_client_metadata", "MCP clients must support the authorization code grant and code response type");
	};
	std::string name = "MCP client";
	if (const Json* value = cmd::field(fields, "client_name")) {
		if (!value->is_string()) throw reject();
		name = lapilli::text::js_trim(value->get<std::string>());
		if (name.empty() || lapilli::text::js_length(name) > 120) throw reject();
	}
	std::string method = "client_secret_basic";
	if (const Json* value = cmd::field(fields, "token_endpoint_auth_method")) {
		if (*value != "none" && *value != "client_secret_basic" && *value != "client_secret_post") throw reject();
		method = value->get<std::string>();
	}
	if (const Json* value = cmd::field(fields, "grant_types")) {
		if (!value->is_array() || value->empty() || value->size() > 2 ||
		    !std::ranges::all_of(*value, [](const Json& type) { return type == "authorization_code" || type == "refresh_token"; }) ||
		    std::find(value->begin(), value->end(), "authorization_code") == value->end()) {
			throw reject();
		}
	}
	if (const Json* value = cmd::field(fields, "response_types"); value != nullptr && *value != Json::array({"code"})) throw reject();

	const auto made = oidc::register_client(ctx.db, Json{{"name", name}, {"redirect_uris", *uris}, {"token_endpoint_auth_method", method}},
	                                        std::nullopt, true);
	Json out = Json::object();
	out["client_id"] = made.client.client_id;
	out["client_id_issued_at"] = core::parse_iso8601(made.client.view.at("createdAt").get<std::string>()).value_or(0) / 1000;
	if (made.secret) {
		out["client_secret"] = *made.secret;
		out["client_secret_expires_at"] = 0;
	}
	out["client_name"] = name;
	out["redirect_uris"] = made.client.redirect_uris;
	out["token_endpoint_auth_method"] = method;
	out["response_types"] = Json::array({"code"});
	out["grant_types"] = Json::array({"authorization_code", "refresh_token"});
	return out;
}

Json create_refresh_challenge(Context& ctx, const Json& fields) {
	const auto text = [&fields](const char* key) {
		const Json* value = cmd::field(fields, key);
		return value != nullptr && value->is_string() ? std::optional(value->get<std::string>()) : std::nullopt;
	};
	const auto refresh_token = text("refresh_token"), device_id = text("device_id"), client_id = text("client_id");
	if (!refresh_token || refresh_token->size() > 48 || !device_id || !is_input_uuid(*device_id) || !present(client_id) ||
	    lapilli::text::js_length(*client_id) > 128) {
		throw OAuthError("invalid_request", "refresh_token, device_id and client_id are required");
	}
	const auto hash = token_hash(ctx.config, refresh_token, false);
	if (!hash) throw invalid_grant();
	const auto grant = grant_of_refresh(ctx.db, *hash, *client_id);
	const auto token = read_refresh(ctx.db, *hash);
	if (!grant || !token || token->used || token->expires_at <= core::now_ms() || (grant->device_id && *grant->device_id != *device_id) ||
	    !current_grant(ctx.db, ctx.config, *grant)) {
		throw invalid_grant();
	}
	const auto key = read_device(ctx.db, ctx.config, *device_id, grant->user_id, grant->binding.project_key, grant->auth_epoch);
	if (!key) throw invalid_grant();

	const std::string id = random_token(""), plaintext = random_token(response_prefix);
	Json envelope = core::mcp_challenge::encrypt(plaintext, id, *device_id, *client_id, *key);
	ctx.redis.set_ex(challenge_key(id), challenge_digest(ctx.config, *hash, *device_id, *client_id, *key, plaintext), oidc::mcp_challenge_ttl);
	envelope["expires_in"] = oidc::mcp_challenge_ttl;
	return envelope;
}

Json introspect(Context& ctx, const oidc::ClientCredentials& caller, const std::optional<std::string>& token,
                const std::optional<std::string>& resource) {
	const Json inactive{{"active", false}};
	std::optional<std::string> project;
	if (present(caller.id) && present(caller.secret)) {
		const auto rows = ctx.db.query("SELECT key, client_secret_hash FROM managed_projects WHERE client_id = $1 AND is_active LIMIT 1", {*caller.id});
		if (!rows.empty() && core::bcrypt::compare(*caller.secret, rows.rows[0][1].value_or(""))) project = rows.rows[0][0];
	}
	if (!project) throw OAuthError("invalid_client", "Invalid project credentials", 401);
	const auto hash = token_hash(ctx.config, token, true);
	if (!hash) return inactive;
	const auto grant = grant_of_access(ctx.db, *hash);
	// ほかのサービス・ほかの resource 宛ての token は、有効かどうかも教えない。
	if (!grant || grant->binding.project_key != *project || (resource && *resource != grant->binding.resource)) return inactive;
	const auto access = read_access(ctx.redis, *hash);
	const auto current = access ? current_grant(ctx.db, ctx.config, *grant) : std::nullopt;
	if (!current) return inactive;
	const auto permissions = oidc::effective_permissions(grant->permissions, current->connector.allowed_permissions, grant->permissions);
	if (permissions.empty()) return inactive;
	// 途中で交換・失効した token を通さないよう、最後にもう一度 DB の現行を確かめる。
	const auto latest = grant_of_access(ctx.db, *hash);
	if (!latest || latest->revoked || access->exp <= core::now_ms() / 1000) return inactive;
	Json out = Json::object();
	out["active"] = true;
	out["sub"] = current->identity.subject;
	out["cr_user_id"] = current->identity.subject;
	out["role"] = current->identity.role;
	out["display_name"] = current->identity.display_name;
	out["project_key"] = grant->binding.project_key;
	out["resource"] = grant->binding.resource;
	out["client_id"] = grant->client_id;
	out["connector_id"] = grant->binding.connector_id;
	out["device_id"] = cmd::nullable(grant->device_id);
	out["scope"] = joined(permissions);
	out["permissions"] = permissions;
	out["exp"] = access->exp;
	out["iat"] = access->iat;
	return out;
}

void revoke_token(Context& ctx, const std::string& client_id, const std::optional<std::string>& token) {
	if (!present(token)) throw OAuthError("invalid_request", "token is required");
	std::optional<Grant> grant;
	if (const auto access = token_hash(ctx.config, token, true)) {
		grant = grant_of_access(ctx.db, *access);
	} else if (const auto refresh = token_hash(ctx.config, token, false)) {
		grant = grant_of_refresh(ctx.db, *refresh, client_id);
	}
	if (!grant || grant->client_id != client_id) return;
	if (const auto hash = revoke_grant(ctx.db, grant->id)) remove_access(ctx.redis, *hash);
}

void register_mcp_commands(Dispatcher& d) {
	d.declare_module("mcp_connector", "Unknown mcp_connector action", false);
	const auto admin = [&d](const char* action, CommandHandler handler) {
		d.add("mcp_connector", action, [handler = std::move(handler)](CommandContext& ctx, const Json& p) {
			if (!is_effective_admin(ctx.db, ctx.user_id)) throw AppError(403, "System admin required");
			return handler(ctx, p);
		});
	};
	admin("create", create_connector);
	admin("list", list_connectors);
	admin("update_permissions", update_permissions);
	admin("set_active", set_active);

	d.declare_module("mcp_grant", "Unknown mcp_grant action", false);
	d.add("mcp_grant", "list", list_grants);
	d.add("mcp_grant", "revoke", revoke_user_grant);

	d.declare_module("mcp_device", "Unknown mcp_device action", false);
	d.add("mcp_device", "register", register_device);
	d.add("mcp_device", "revoke", revoke_device);
	d.add("mcp_device", "list", list_devices);
}

} // namespace cr::app::mcp

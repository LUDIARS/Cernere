// Domain: oidc-provider
// @spec OIDC Provider (Cernere を IdP とする OpenID Connect) / 5. クライアント (RP) 管理
#include "app/oidc_clients.hpp"

#include "app/command_util.hpp"
#include "app/consent.hpp"
#include "core/bcrypt.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"

namespace cr::app::oidc {

namespace {

const std::string& columns() {
	static const std::string list =
	    "id, client_id, name, redirect_uris, scopes, is_active, token_endpoint_auth_method, mcp_only, consent_mode, consent, " +
	    cmd::iso("last_used_at") + " AS last_used_at, " + cmd::iso("created_at") + " AS created_at, client_secret_hash";
	return list;
}

Client client_from(const io::PgRows& rows) {
	const auto text = [&rows](const char* column) { return rows.at(0, column).value_or(""); };
	const auto flag = [&rows](const char* column) { return rows.at(0, column) == io::PgValue("t"); };
	const Json redirects = cmd::parse_jsonb(rows.at(0, "redirect_uris"));
	const Json scopes = cmd::parse_jsonb(rows.at(0, "scopes"));
	Client c;
	c.client_id = text("client_id");
	c.name = text("name");
	c.secret_hash = text("client_secret_hash");
	c.auth_method = text("token_endpoint_auth_method");
	c.redirect_uris = string_list(redirects);
	c.scopes = string_list(scopes);
	c.active = flag("is_active");
	c.mcp_only = flag("mcp_only");
	c.consent = cmd::parse_jsonb(rows.at(0, "consent"));
	const std::string mode = text("consent_mode");
	Json view = Json::object();
	view["id"] = text("id");
	view["clientId"] = c.client_id;
	view["name"] = c.name;
	view["redirectUris"] = redirects;
	view["scopes"] = scopes;
	view["isActive"] = c.active;
	view["tokenEndpointAuthMethod"] = c.auth_method;
	view["mcpOnly"] = c.mcp_only;
	view["consentMode"] = mode == "warn" || mode == "enforce" ? mode : "off";
	view["consent"] = c.consent;
	view["lastUsedAt"] = cmd::nullable(rows.at(0, "last_used_at"));
	view["createdAt"] = cmd::nullable(rows.at(0, "created_at"));
	c.view = std::move(view);
	return c;
}

Client require_updated(const io::PgRows& rows) {
	if (rows.empty()) throw AppError(404, "OIDC client not found");
	return client_from(rows);
}

bool is_loopback(const lapilli::url::Url& url) { return url.hostname == "localhost" || url.hostname == "127.0.0.1"; }

// normalizeRedirectUris + (MCP 専用なら) validateMcpRedirectUris。
Strings redirect_uris(const Json& input, bool mcp) {
	if (!input.is_array()) throw AppError(400, "redirect_uris must be an array");
	Strings out;
	for (const auto& item : input) {
		if (!item.is_string()) throw AppError(400, "redirect_uris must be an array of strings");
		std::string uri = lapilli::text::js_trim(item.get<std::string>());
		if (uri.empty()) continue;
		const auto url = lapilli::url::parse(uri);
		if (!url) throw AppError(400, "invalid redirect_uri: " + uri);
		if (!url->hash.empty()) throw AppError(400, "redirect_uri must not contain a fragment: " + uri);
		// http は手元の開発 (localhost) だけ。
		if (url->protocol != "https:" && !(url->protocol == "http:" && is_loopback(*url))) {
			throw AppError(400, "redirect_uri must use https (got " + uri + ")");
		}
		if (mcp && (uri.find('#') != std::string::npos || !url->username.empty() || !url->password.empty())) {
			throw AppError(400, "Invalid MCP redirect_uri");
		}
		out.push_back(std::move(uri));
	}
	if (out.empty()) throw AppError(400, "at least one redirect_uri is required");
	return out;
}

Strings client_scopes(const Json* input) {
	if (input == nullptr || input->is_null()) return supported_scopes();
	if (!input->is_array()) throw AppError(400, "scopes must be an array");
	Strings out;
	for (const auto& item : *input) {
		if (!item.is_string()) throw AppError(400, "scopes must be an array of strings");
		auto scope = lapilli::text::js_trim(item.get<std::string>());
		if (scope.empty()) continue;
		if (!contains(supported_scopes(), scope)) throw AppError(400, "unsupported scope: " + scope);
		out.push_back(std::move(scope));
	}
	if (!contains(out, "openid")) out.insert(out.begin(), "openid");
	return out;
}

const Json* first_field(const Json& p, const char* a, const char* b) {
	const Json* value = cmd::field(p, a);
	return value != nullptr && !value->is_null() ? value : cmd::field(p, b);
}

std::string new_secret() { return lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32)); }

Json with_secret(const Client& client, const std::optional<std::string>& secret) {
	Json out = Json::object();
	out["client"] = client.view;
	out["clientSecret"] = secret ? Json(*secret) : Json(nullptr);
	return out;
}

Client require_client(io::Database& db, const std::string& client_id) {
	auto client = find_client(db, client_id);
	if (!client) throw AppError(404, "OIDC client not found");
	return std::move(*client);
}

Json rotate_secret(CommandContext& ctx, const Json& p) {
	const auto client = require_client(ctx.db, cmd::require_str(p, "clientId"));
	if (client.auth_method == "none") throw AppError(400, "Public clients have no secret");
	const std::string secret = new_secret();
	const auto rows = ctx.db.query("UPDATE oidc_clients SET client_secret_hash = $2, updated_at = now() WHERE client_id = $1 RETURNING " + columns(),
	                               {client.client_id, core::bcrypt::hash(secret)});
	return with_secret(require_updated(rows), secret);
}

Json update_redirect_uris(CommandContext& ctx, const Json& p) {
	const std::string client_id = cmd::require_str(p, "clientId");
	const Json* input = first_field(p, "redirectUris", "redirect_uris");
	Json result;
	ctx.db.transaction([&](io::Database& tx) {
		// MCP 専用かどうかで規則が変わるので、行を確保してから検査する。
		const auto current = tx.query("SELECT mcp_only FROM oidc_clients WHERE client_id = $1 FOR UPDATE", {client_id});
		const bool mcp = !current.empty() && current.rows[0][0] == io::PgValue("t");
		const Strings uris = redirect_uris(input == nullptr ? Json() : *input, mcp);
		result = require_updated(tx.query("UPDATE oidc_clients SET redirect_uris = $2::jsonb, updated_at = now() WHERE client_id = $1 RETURNING " + columns(),
		                                  {client_id, Json(uris).dump()}))
		             .view;
	});
	return result;
}

Json set_active(CommandContext& ctx, const Json& p, bool active) {
	return require_updated(ctx.db.query("UPDATE oidc_clients SET is_active = $2, updated_at = now() WHERE client_id = $1 RETURNING " + columns(),
	                                    {cmd::require_str(p, "clientId"), active ? "true" : "false"}))
	    .view;
}

// updateConsent: 宣言は client の scope を上限に検証し、版を下げる更新を断る。渡さなかった項目は変えない。
Json update_consent(CommandContext& ctx, const Json& p) {
	const std::string client_id = cmd::require_str(p, "clientId");
	const Json* mode = first_field(p, "consentMode", "consent_mode");
	const Json* consent = cmd::field(p, "consent");
	Json result;
	ctx.db.transaction([&](io::Database& tx) {
		const auto rows = tx.query("SELECT " + columns() + " FROM oidc_clients WHERE client_id = $1 FOR UPDATE", {client_id});
		const Client current = require_updated(rows);
		std::string next_mode = rows.at(0, "consent_mode").value_or("off");
		io::PgValue next_consent = rows.at(0, "consent");
		if (mode != nullptr) {
			if (*mode != "off" && *mode != "warn" && *mode != "enforce") throw AppError(400, "consentMode must be off, warn or enforce");
			next_mode = mode->get<std::string>();
		}
		if (consent != nullptr) {
			if (consent->is_null()) {
				next_consent.reset();
			} else {
				const auto errors = consent_declaration_errors(Json{{"consent", *consent}}, current.consent, current.scopes);
				if (!errors.empty()) {
					std::string message = "Invalid consent declaration: ";
					for (std::size_t i = 0; i < errors.size(); ++i) message += (i == 0 ? "" : "; ") + errors[i];
					throw AppError(400, message);
				}
				next_consent = lapilli::json::stringify(*consent);
			}
		}
		result = require_updated(tx.query("UPDATE oidc_clients SET consent_mode = $2, consent = $3::jsonb, updated_at = now() WHERE client_id = $1 RETURNING " + columns(),
		                                  {client_id, next_mode, next_consent}))
		             .view;
	});
	return result;
}

} // namespace

std::optional<Client> find_client(io::Database& db, const std::string& client_id) {
	// NUL は Postgres の text に入らないので、問い合わせずに「無い」とする。
	if (client_id.empty() || client_id.contains('\0')) return std::nullopt;
	const auto rows = db.query("SELECT " + columns() + " FROM oidc_clients WHERE client_id = $1 LIMIT 1", {client_id});
	if (rows.empty()) return std::nullopt;
	return client_from(rows);
}

Client authenticate_client(io::Database& db, const ClientCredentials& given) {
	if (!given.id || given.id->empty()) throw OAuthError("invalid_client", "client_id is required", 401);
	auto client = find_client(db, *given.id);
	if (!client || !client->active) throw OAuthError("invalid_client", "unknown or inactive client", 401);
	if (client->auth_method == "none") {
		if (given.method || given.secret) throw OAuthError("invalid_client", "Public clients must omit client credentials", 401);
		return std::move(*client);
	}
	// MCP 専用の client は、登録した方式だけで認証する。
	if (!given.secret || given.secret->empty() || (client->mcp_only && given.method != client->auth_method)) {
		throw OAuthError("invalid_client", "Client authentication failed", 401);
	}
	if (!core::bcrypt::compare(*given.secret, client->secret_hash)) throw OAuthError("invalid_client", "invalid client credentials", 401);
	return std::move(*client);
}

Registered register_client(io::Database& db, const Json& input, const std::optional<std::string>& created_by, bool mcp_registration) {
	const Json* raw_name = cmd::field(input, "name");
	const std::string name = raw_name != nullptr && raw_name->is_string() ? lapilli::text::js_trim(raw_name->get<std::string>()) : "";
	if (name.empty()) throw AppError(400, "name is required");
	const Json* raw_method = cmd::field(input, "token_endpoint_auth_method");
	std::string method = "client_secret_basic";
	if (raw_method != nullptr && !raw_method->is_null()) method = raw_method->is_string() ? raw_method->get<std::string>() : std::string();
	if (method != "none" && method != "client_secret_basic" && method != "client_secret_post") {
		throw AppError(400, "Invalid token_endpoint_auth_method");
	}
	const Json* raw_mcp = cmd::field(input, "mcp_only");
	const bool mcp = mcp_registration || method == "none" || (raw_mcp != nullptr && *raw_mcp == true);
	const Json* raw_uris = first_field(input, "redirectUris", "redirect_uris");
	const Strings uris = redirect_uris(raw_uris == nullptr ? Json() : *raw_uris, mcp);
	const Strings scopes = client_scopes(cmd::field(input, "scopes"));

	std::optional<std::string> secret;
	if (method != "none") secret = new_secret();
	const auto rows = db.query(
	    "INSERT INTO oidc_clients (client_id, client_secret_hash, token_endpoint_auth_method, mcp_only, name, redirect_uris, scopes, created_by) "
	    "VALUES ($1, $2, $3, $4, $5, $6::jsonb, $7::jsonb, $8) RETURNING " + columns(),
	    {"oidc_" + lapilli::crypto::random_hex(12), secret ? core::bcrypt::hash(*secret) : std::string(), method, mcp ? "true" : "false", name,
	     Json(uris).dump(), Json(scopes).dump(), created_by ? io::PgValue(*created_by) : io::PgValue()});
	return {require_updated(rows), secret};
}

void register_client_commands(Dispatcher& d, const OidcKeys& keys) {
	const auto admin = [&d](const char* module, const char* action, CommandHandler handler) {
		d.add(module, action, [handler = std::move(handler)](CommandContext& ctx, const Json& p) {
			if (!is_effective_admin(ctx.db, ctx.user_id)) throw AppError(403, "System admin required");
			return handler(ctx, p);
		});
	};
	d.declare_module("oidc_client", "Unknown oidc_client action", true);
	admin("oidc_client", "list", [](CommandContext& ctx, const Json&) {
		Json out = Json::array();
		for (const auto& row : ctx.db.query("SELECT client_id FROM oidc_clients ORDER BY created_at, client_id").rows) {
			if (const auto client = find_client(ctx.db, *row[0])) out.push_back(client->view);
		}
		return out;
	});
	admin("oidc_client", "register", [](CommandContext& ctx, const Json& p) {
		const auto made = register_client(ctx.db, p, ctx.user_id, false);
		return with_secret(made.client, made.secret);
	});
	admin("oidc_client", "rotate_secret", rotate_secret);
	admin("oidc_client", "update_redirect_uris", update_redirect_uris);
	admin("oidc_client", "enable", [](CommandContext& ctx, const Json& p) { return set_active(ctx, p, true); });
	admin("oidc_client", "disable", [](CommandContext& ctx, const Json& p) { return set_active(ctx, p, false); });
	admin("oidc_client", "update_consent", update_consent);

	d.declare_module("oidc_keys", "Unknown oidc_keys action", true);
	admin("oidc_keys", "status", [&keys](CommandContext&, const Json&) { return keys.status(); });
}

} // namespace cr::app::oidc

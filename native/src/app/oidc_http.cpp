// Domain: oidc-provider
// @spec OIDC Provider (Cernere を IdP とする OpenID Connect) / 2. エンドポイント
#include "app/oidc_http.hpp"

#include <algorithm>
#include <array>
#include <string_view>
#include <utility>

#include "app/command_util.hpp"
#include "app/mcp.hpp"
#include "core/client_ip.hpp"
#include "core/jwt.hpp"
#include "core/log.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"

namespace cr::app::front {

namespace {

using oidc::ClientCredentials;
using oidc::OAuthError;
using oidc::Provider;

constexpr std::size_t max_body_bytes = 32768;

struct PathView {
	std::string_view method;
	std::string_view path;
};
constexpr auto paths = std::to_array<PathView>({
    {"GET", "/.well-known/openid-configuration"},
    {"GET", "/.well-known/oauth-authorization-server"},
    {"GET", "/.well-known/jwks.json"},
    {"GET", "/oidc/authorize"},
    {"GET", "/oidc/userinfo"},
    {"POST", "/oidc/token"},
    {"POST", "/oidc/register"},
    {"POST", "/oidc/introspect"},
    {"POST", "/oidc/revoke"},
    {"POST", oidc::mcp_challenge_path},
    {"GET", "/api/auth/oidc/request"},
    {"POST", "/api/auth/oidc/approve"},
    {"POST", "/api/auth/oidc/deny"},
});

/** 外の RP 向けの JSON。既定では残させない。 */
Response public_json(int status, const Json& body, const char* cache = "no-store") {
	Response res;
	res.status = status;
	res.headers = {{"Content-Type", "application/json"}, {"Access-Control-Allow-Origin", "*"}, {"Cache-Control", cache}};
	res.body = lapilli::json::stringify(body);
	return res;
}

Response redirect(std::string location) {
	Response res;
	res.status = 302;
	res.headers = {{"Location", std::move(location)}, {"Cache-Control", "no-store"}};
	return res;
}

std::string escape_html(std::string_view text) {
	std::string out;
	for (const char c : text) {
		switch (c) {
		case '&': out += "&amp;"; break;
		case '<': out += "&lt;"; break;
		case '>': out += "&gt;"; break;
		case '"': out += "&quot;"; break;
		case '\'': out += "&#39;"; break;
		default: out += c;
		}
	}
	return out;
}

/** 安全に返す先が無い authorize の失敗。 */
Response html_error(int status, std::string_view message) {
	Response res;
	res.status = status;
	res.headers = {{"Content-Type", "text/html; charset=utf-8"}};
	res.body = "<!doctype html><meta charset=\"utf-8\"><title>Authorization error</title>"
	           "<body style=\"font-family:system-ui;padding:2rem\"><h1>Authorization error</h1><p>" +
	           escape_html(message) + "</p></body>";
	return res;
}

Response oauth_error(const Config& config, const OAuthError& e) {
	Json body = Json::object();
	body["error"] = e.error();
	body["error_description"] = e.what();
	if (e.error() == "device_challenge_required") body["challenge_endpoint"] = config.oidc_issuer + oidc::mcp_challenge_path;
	Response res = public_json(e.status(), body);
	if (e.status() == 401) res.headers.emplace_back("WWW-Authenticate", "Basic realm=\"Cernere\"");
	return res;
}

/** 中身は出さず、種類だけを残す。 */
void log_failure(std::string_view path, const std::exception& e) {
	const char* kind = dynamic_cast<const io::DbError*>(&e) != nullptr      ? "database"
	                   : dynamic_cast<const io::RedisError*>(&e) != nullptr ? "redis"
	                                                                        : "internal";
	core::log::error("[oidc] " + std::string(path) + " failed: " + kind);
}

// ── 要求の読み取り ──────────────────────────────────────────

/** readOAuthFields: form か JSON の項目。form で同じ名前が 2 度あれば断る。 */
Json oauth_fields(const Request& request) {
	if (header_or_empty(request, "content-type").find("application/json") == std::string::npos) {
		Json fields = Json::object();
		for (auto& [name, value] : lapilli::url::parse_query(request.body)) {
			if (fields.contains(name)) throw OAuthError("invalid_request", "Repeated OAuth parameter");
			fields[name] = std::move(value);
		}
		return fields;
	}
	auto fields = lapilli::json::try_parse(request.body);
	if (!fields || !fields->is_object()) throw OAuthError("invalid_request", "Expected a JSON object");
	return std::move(*fields);
}

std::optional<std::string> text_field(const Json& fields, const char* key) {
	const Json* value = cmd::field(fields, key);
	if (value == nullptr) return std::nullopt;
	if (!value->is_string()) throw OAuthError("invalid_request", std::string(key) + " must be a string");
	return value->get<std::string>();
}

/** "Basic <base64>" の中身。形が違えば nullopt。 */
std::optional<std::string> basic_payload(std::string_view header) {
	constexpr std::string_view scheme = "basic ";
	if (header.size() <= scheme.size() || !lapilli::text::ascii_iequals(header.substr(0, scheme.size()), scheme)) return std::nullopt;
	std::string encoded(header.substr(scheme.size()));
	// Node の Buffer は詰め文字の無い base64 も読む。長さを揃えてから厳格に読む。
	while (!encoded.empty() && encoded.back() == '=') encoded.pop_back();
	encoded.append((4 - encoded.size() % 4) % 4, '=');
	return lapilli::crypto::base64_decode(encoded);
}

/** clientParams: Basic か本文の、どちらか一方だけ。 */
ClientCredentials client_credentials(const Json& fields, const std::string& header) {
	auto id = text_field(fields, "client_id");
	auto secret = text_field(fields, "client_secret");
	if (header.empty()) {
		const auto method = secret ? std::optional<std::string>("client_secret_post") : std::nullopt;
		return {std::move(id), std::move(secret), method};
	}
	const auto payload = secret ? std::nullopt : basic_payload(header);
	const auto separator = payload ? payload->find(':') : std::string::npos;
	if (separator != std::string::npos && separator > 0) {
		auto basic_id = lapilli::url::decode_uri_component(std::string_view(*payload).substr(0, separator));
		auto basic_secret = lapilli::url::decode_uri_component(std::string_view(*payload).substr(separator + 1));
		if (basic_id && basic_secret && (!id || id == basic_id)) return {std::move(basic_id), std::move(basic_secret), "client_secret_basic"};
	}
	throw OAuthError("invalid_client", "Invalid client authentication", 401);
}

oidc::TokenRequest token_request(const Json& fields, const std::string& header) {
	oidc::TokenRequest r;
	r.client = client_credentials(fields, header);
	r.grant_type = text_field(fields, "grant_type");
	r.code = text_field(fields, "code");
	r.redirect_uri = text_field(fields, "redirect_uri");
	r.code_verifier = text_field(fields, "code_verifier");
	r.mcp.refresh_token = text_field(fields, "refresh_token");
	r.mcp.resource = text_field(fields, "resource");
	r.mcp.device_id = text_field(fields, "device_id");
	r.mcp.challenge_id = text_field(fields, "challenge_id");
	r.mcp.challenge_response = text_field(fields, "challenge_response");
	return r;
}

// ── 外の RP 向け ────────────────────────────────────────────

Response authorize(Provider& p, const Request& request) {
	try {
		const auto outcome = oidc::create_authorization(p, lapilli::url::parse_query(request.query));
		if (outcome.request_id.empty()) return redirect(outcome.url);
		return redirect(p.config.frontend_url + "/oidc/consent?request_id=" + lapilli::url::encode_uri_component(outcome.request_id));
	} catch (const AppError& e) {
		return html_error(e.status(), e.what());
	} catch (const std::exception& e) {
		log_failure(request.path, e);
		return html_error(500, "Internal server error");
	}
}

/** MCP の自己登録と端末確認は誰でも呼べるので、接続元ごとに数える。 */
void limit_open_endpoint(SessionStore& sessions, const Config& config, const Request& request, const std::string& action, std::int64_t max) {
	const std::string key = "mcp-oauth:" + action + ":" + core::rate_limit_subject(client_ip(config, request));
	try {
		sessions.check_rate_limit(key, max, 60);
	} catch (const AppError&) {
		throw OAuthError("slow_down", "Too many requests", 429);
	}
}

/**
 * client の口は、名乗った client と接続元の組ごとに数える。資格を確かめる前なので、client だけで数えると、
 * 番号を知っている他人が、その client の枠を使い切れてしまう。
 */
void limit_client(SessionStore& sessions, const Config& config, const Request& request, const char* action, const ClientCredentials& client,
                  std::int64_t max) {
	const auto id = lapilli::crypto::sha256_hex(client.id.value_or(""));
	limit_open_endpoint(sessions, config, request, std::string(action) + ":" + id, max);
}
constexpr std::int64_t client_requests_per_minute = 600;
/** 資源の側は、要求を受けるたびに確かめる。 */
constexpr std::int64_t introspections_per_minute = 6000;

Response oauth_post(Provider& p, SessionStore& sessions, const Request& request) {
	const Json fields = oauth_fields(request);
	const std::string header = header_or_empty(request, "authorization");
	mcp::Context context{p.db, p.redis, p.config};
	if (request.path == "/oidc/token") {
		const auto token = token_request(fields, header);
		limit_client(sessions, p.config, request, "token", token.client, client_requests_per_minute);
		return public_json(200, oidc::exchange_token(p, token));
	}
	if (request.path == "/oidc/register") {
		limit_open_endpoint(sessions, p.config, request, "register", 20);
		return public_json(201, mcp::register_dynamic_client(context, fields));
	}
	if (request.path == oidc::mcp_challenge_path) {
		limit_open_endpoint(sessions, p.config, request, "challenge", 120);
		return public_json(200, mcp::create_refresh_challenge(context, fields));
	}
	if (request.path == "/oidc/introspect") {
		const auto credentials = client_credentials(fields, header);
		limit_client(sessions, p.config, request, "introspect", credentials, introspections_per_minute);
		return public_json(200, mcp::introspect(context, credentials, text_field(fields, "token"), text_field(fields, "resource")));
	}
	const auto credentials = client_credentials(fields, header);
	limit_client(sessions, p.config, request, "revoke", credentials, client_requests_per_minute);
	const auto client = oidc::authenticate_client(p.db, credentials);
	mcp::revoke_token(context, client.client_id, text_field(fields, "token"));
	Response res;
	res.headers = {{"Cache-Control", "no-store"}, {"Access-Control-Allow-Origin", "*"}};
	return res;
}

Response run_oauth_post(Provider& p, SessionStore& sessions, const Request& request) {
	try {
		if (request.body.size() > max_body_bytes) throw OAuthError("invalid_request", "Request body too large");
		return oauth_post(p, sessions, request);
	} catch (const OAuthError& e) {
		return oauth_error(p.config, e);
	} catch (const AppError& e) {
		if (e.status() == 400) return oauth_error(p.config, {"invalid_request", e.what()});
		log_failure(request.path, e);
	} catch (const std::exception& e) {
		log_failure(request.path, e);
	}
	if (request.path == "/oidc/token") return public_json(500, Json{{"error", "server_error"}, {"error_description", "internal error"}});
	// 確かめられない token は使えないものとして答える。
	if (request.path == "/oidc/introspect") return public_json(200, Json{{"active", false}});
	return oauth_error(p.config, {"server_error", "MCP authorization is temporarily unavailable", 503});
}

Response run_userinfo(Provider& p, const Request& request) {
	try {
		return public_json(200, oidc::userinfo(p, core::jwt::extract_bearer(header_or_empty(request, "authorization"))));
	} catch (const AppError&) {
		// 理由は相手に教えない。
	} catch (const std::exception& e) {
		log_failure(request.path, e);
	}
	Response res = public_json(401, Json{{"error", "invalid_token"}, {"error_description", "Token is invalid or authorization changed"}});
	res.headers.emplace_back("WWW-Authenticate", "Bearer error=\"invalid_token\"");
	return res;
}

// ── 同意の画面向け ──────────────────────────────────────────

Response screen_json(const Config& config, int status, const Json& body) {
	Response res = json_response(config, status, body);
	res.headers.emplace_back("Cache-Control", "no-store");
	return res;
}

std::optional<oidc::Strings> string_array(const Json& body, const char* key) {
	const Json* value = cmd::field(body, key);
	if (value == nullptr) return std::nullopt;
	if (!value->is_array() || !std::ranges::all_of(*value, [](const Json& item) { return item.is_string(); })) {
		throw AppError(400, std::string(key) + " must be an array of permission keys");
	}
	return oidc::string_list(*value);
}

Json bearer_claims(Provider& p, const std::string& token) { return verify_user_token(p.db, p.config, token, core::now_ms() / 1000); }

Response screen(Provider& p, const Request& request) {
	const auto token = core::jwt::extract_bearer(header_or_empty(request, "authorization"));
	if (request.method == "GET") {
		const auto id = lapilli::url::query_get(lapilli::url::parse_query(request.query), "request_id").value_or("");
		// ログイン前の表示にも使うので token は任意。
		const auto info = oidc::consent_info(p, id, token && !token->empty() ? std::optional(bearer_claims(p, *token)) : std::nullopt);
		if (!info) throw AppError(404, "Invalid or expired authorization request");
		return screen_json(p.config, 200, *info);
	}
	const bool approve = request.path == "/api/auth/oidc/approve";
	if (approve && (!token || token->empty())) throw AppError(401, "No token provided");
	if (request.body.size() > max_body_bytes) throw AppError(400, "Request body too large");
	const Json claims = approve ? bearer_claims(p, *token) : Json();
	const Json body = lapilli::json::try_parse(request.body).value_or(Json::object());
	const Json* raw_id = cmd::field(body, "request_id");
	const std::string id = raw_id != nullptr && raw_id->is_string() ? raw_id->get<std::string>() : std::string();
	if (id.empty()) throw AppError(400, "request_id is required");
	if (!approve) return screen_json(p.config, 200, oidc::deny(p, id));
	const auto recommended = string_array(body, "recommended");
	return screen_json(p.config, 200, oidc::approve(p, id, claims, recommended ? std::optional<Json>(*recommended) : std::nullopt,
	                                                string_array(body, "mcp_permissions")));
}

Response run_screen(Provider& p, const Request& request) {
	try {
		return screen(p, request);
	} catch (const AppError& e) {
		Json body{{"error", e.what()}};
		if (!e.code().empty()) body["code"] = e.code();
		return screen_json(p.config, e.status(), body);
	} catch (const std::exception& e) {
		log_failure(request.path, e);
		return screen_json(p.config, 500, Json{{"error", "Internal server error"}});
	}
}

} // namespace

bool is_oidc_path(const Request& request) {
	const std::string_view method = request.method == "OPTIONS" ? std::string_view("POST") : std::string_view(request.method);
	return std::ranges::any_of(paths, [&](const PathView& route) {
		return route.method == method && route.path == request.path && (request.method != "OPTIONS" || route.path.starts_with("/oidc/"));
	});
}

Response handle_oidc(Provider& provider, SessionStore& sessions, const Request& request) {
	if (request.method == "OPTIONS") {
		Response res;
		res.status = 204;
		res.headers = {{"Access-Control-Allow-Origin", "*"},
		               {"Access-Control-Allow-Methods", "POST, OPTIONS"},
		               {"Access-Control-Allow-Headers", "Content-Type, Authorization"}};
		return res;
	}
	if (!provider.keys.enabled()) {
		return public_json(503, Json{{"error", "oidc_disabled"}, {"error_description", "OIDC provider is not configured"}});
	}
	if (request.path == "/.well-known/jwks.json") return public_json(200, provider.keys.jwks(), "public, max-age=300");
	if (request.path.starts_with("/.well-known/")) return public_json(200, oidc::discovery(provider.config.oidc_issuer), "public, max-age=300");
	if (request.path.starts_with("/api/auth/oidc/")) return run_screen(provider, request);
	if (request.path == "/oidc/authorize") return authorize(provider, request);
	if (request.path == "/oidc/userinfo") return run_userinfo(provider, request);
	return run_oauth_post(provider, sessions, request);
}

} // namespace cr::app::front

#include "app/google_oidc.hpp"

#include <algorithm>
#include <array>
#include <regex>
#include <set>

#include "core/rs256.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"

namespace cr::app::google {

namespace {

constexpr std::int64_t request_ttl_seconds = 600;
constexpr std::int64_t clock_tolerance = 60;

/** requireGoogleConfig: 設定を確かめて、許可する Workspace の domain を返す (空 = 制限なし)。 */
std::vector<std::string> require_config(const Config& config) {
	using lapilli::text::js_trim;
	const auto unavailable = [](const char* message) { return AppError(503, message); };
	if (js_trim(config.google.client_id).empty() || js_trim(config.google.client_secret).empty()) {
		throw unavailable("Google OIDC is not configured");
	}
	const auto redirect = lapilli::url::parse(config.google.redirect_uri);
	if (!redirect) throw unavailable("Invalid Google redirect URI configuration");
	static const std::set<std::string> local = {"localhost", "127.0.0.1", "[::1]"};
	if (!redirect->username.empty() || !redirect->password.empty() || !redirect->hash.empty() ||
	    (redirect->protocol != "https:" && !(redirect->protocol == "http:" && local.contains(redirect->hostname)))) {
		throw unavailable("Google redirect URI must use HTTPS outside localhost");
	}
	std::vector<std::string> domains;
	for (const auto& raw : lapilli::text::split(config.google_hosted_domains, ',')) {
		auto domain = lapilli::text::ascii_lower(js_trim(raw));
		if (!domain.empty()) domains.push_back(std::move(domain));
	}
	static const std::regex shape("(?:[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\\.)+[a-z]{2,63}");
	if ((!js_trim(config.google_hosted_domains).empty() && domains.empty()) ||
	    std::any_of(domains.begin(), domains.end(), [](const auto& d) { return d.size() > 253 || !std::regex_match(d, shape); })) {
		throw unavailable("Invalid Google hosted domain configuration");
	}
	return domains;
}

std::string request_key(const std::string& state) {
	if (state.empty() || state.size() > 4096) throw AppError(400, "Invalid Google sign-in state");
	return "googleoidc:" + lapilli::crypto::sha256_hex(state);
}

std::string random_token() { return lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32)); }

/** consumeGoogleOidcRequest: 一度だけ取り出し、決まった形でなければ断る。Node 版の記録も読む。 */
Json consume_request(io::Redis& redis, const std::string& state) {
	const auto raw = redis.getdel(request_key(state));
	const auto record = raw ? lapilli::json::try_parse(*raw) : std::optional<Json>(Json(nullptr));
	if (!record) throw AppError(401, "Invalid Google sign-in request; start again");
	static const std::regex token("[A-Za-z0-9_-]{43}");
	const auto text = [&](const char* key) {
		const auto it = record->find(key);
		return it != record->end() && it->is_string() ? it->get<std::string>() : std::string();
	};
	static const std::array<std::string_view, 6> keys = {"clientId", "redirectUri", "nonce", "codeVerifier", "oidcRequestId", "browserState"};
	bool valid = record->is_object();
	if (valid) {
		for (const auto& [key, value] : record->items()) {
			valid = valid && value.is_string() && std::find(keys.begin(), keys.end(), key) != keys.end();
		}
	}
	if (!valid || text("clientId").empty() || text("redirectUri").empty() || !std::regex_match(text("nonce"), token) ||
	    !std::regex_match(text("codeVerifier"), token)) {
		throw AppError(401, "Google sign-in expired or already used; start again");
	}
	return *record;
}

std::string claim(const Json& claims, const char* key) {
	const auto it = claims.find(key);
	return it != claims.end() && it->is_string() ? it->get<std::string>() : std::string();
}

bool printable(const std::string& value, std::size_t max) {
	return !value.empty() && value.size() <= max &&
	       std::all_of(value.begin(), value.end(), [](unsigned char c) { return c >= 0x21 && c <= 0x7e; });
}

bool email_shape(const std::string& value) {
	static const std::regex shape("[^\\s@]+@[^\\s@]+\\.[^\\s@]+");
	return lapilli::text::js_length(value) <= 254 && std::regex_match(value, shape);
}

[[noreturn]] void invalid_token() { throw AppError(401, "Invalid Google ID token"); }

} // namespace

Identity verify_id_token(External& external, const std::string& token, const Expected& expected, std::int64_t now_ms) {
	if (expected.client_id.empty() || expected.nonce.empty()) invalid_token();
	const auto kid = core::rs256::key_id(token);
	if (!kid || kid->empty() || lapilli::text::js_length(*kid) > 200) invalid_token();
	const auto key = external.google_keys.get(external.fetch, *kid, now_ms);
	const std::int64_t now = now_ms / 1000;
	try {
		const Json claims = core::rs256::verify(token, key, now, clock_tolerance);
		const auto require = [](bool ok) {
			if (!ok) throw core::jwt::JwtError(core::jwt::JwtErrorKind::claims, "Invalid identity claims");
		};
		const std::string issuer = claim(claims, "iss");
		require(core::rs256::has_audience(claims, expected.client_id));
		require(issuer == "https://accounts.google.com" || issuer == "accounts.google.com");
		Identity identity{claim(claims, "sub"), claim(claims, "email"), std::nullopt, std::nullopt};
		require(printable(identity.sub, 255));
		require(claims.contains("iat") && claims.contains("exp") && core::jwt::is_js_safe_integer(claims.at("iat")) &&
		        core::jwt::is_js_safe_integer(claims.at("exp")));
		const double iat = lapilli::json::js_number_value(claims.at("iat")), exp = lapilli::json::js_number_value(claims.at("exp"));
		require(iat <= static_cast<double>(now + clock_tolerance) && exp > iat);
		require(claim(claims, "nonce") == expected.nonce);
		const bool party = claims.contains("azp");
		require(!party || claim(claims, "azp") == expected.client_id);
		require(party || !claims.at("aud").is_array() || claims.at("aud").size() <= 1);
		require(claims.value("email_verified", Json()) == true && email_shape(identity.email));
		if (!expected.hosted_domains.empty()) {
			const auto domain = lapilli::text::ascii_lower(claim(claims, "hd"));
			require(std::find(expected.hosted_domains.begin(), expected.hosted_domains.end(), domain) != expected.hosted_domains.end());
		}
		if (const auto name = lapilli::text::js_trim(claim(claims, "name")); !name.empty()) {
			identity.name = lapilli::text::js_slice(name, 0, 200);
		}
		if (const auto picture = claim(claims, "picture");
		    lapilli::text::ascii_iequals(picture.substr(0, 8), "https://") && lapilli::text::js_length(picture) <= 2048) {
			identity.picture = picture;
		}
		return identity;
	} catch (const core::jwt::JwtError&) {
		throw AppError(401, "Google identity could not be verified");
	}
}

std::string start(io::Redis& redis, const Config& config, const std::string& state) {
	const auto domains = require_config(config);
	const std::string nonce = random_token(), verifier = random_token();
	Json record = Json::object();
	record["clientId"] = config.google.client_id;
	record["redirectUri"] = config.google.redirect_uri;
	record["nonce"] = nonce;
	record["codeVerifier"] = verifier;
	redis.set_ex(request_key(state), lapilli::json::stringify(record), request_ttl_seconds);
	lapilli::url::QueryList params = {{"client_id", config.google.client_id},
	                                  {"redirect_uri", config.google.redirect_uri},
	                                  {"response_type", "code"},
	                                  {"scope", "openid email profile"},
	                                  {"state", state},
	                                  {"nonce", nonce},
	                                  {"code_challenge", lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(verifier))},
	                                  {"code_challenge_method", "S256"}};
	if (domains.size() == 1) params.emplace_back("hd", domains.front());
	return "https://accounts.google.com/o/oauth2/v2/auth?" + lapilli::url::serialize_query(params);
}

Identity complete(External& external, io::Redis& redis, const Config& config, const std::string& state, const std::string& code) {
	const auto domains = require_config(config);
	if (code.empty() || lapilli::text::js_length(code) > 4096) throw AppError(400, "Invalid Google authorization code");
	const Json request = consume_request(redis, state);
	if (request.at("clientId") != config.google.client_id || request.at("redirectUri") != config.google.redirect_uri) {
		throw AppError(401, "Google sign-in configuration changed; start again");
	}
	std::optional<Json> token;
	try {
		OutboundRequest exchange;
		exchange.method = "POST";
		exchange.url = "https://oauth2.googleapis.com/token";
		exchange.headers = {{"Content-Type", "application/x-www-form-urlencoded"}, {"Accept", "application/json"}};
		exchange.body = lapilli::url::serialize_query({{"client_id", config.google.client_id},
		                                               {"client_secret", config.google.client_secret},
		                                               {"redirect_uri", config.google.redirect_uri},
		                                               {"grant_type", "authorization_code"},
		                                               {"code", code},
		                                               {"code_verifier", request.at("codeVerifier").get<std::string>()}});
		const auto response = external.fetch(exchange);
		if (response.ok()) token = response.json();
	} catch (const std::exception&) {
		// 通信の失敗も、交換を断られたのと同じ案内にする。
	}
	if (!token) throw AppError(401, "Google authorization code could not be exchanged; start again");
	const std::string id_token = token->is_object() ? claim(*token, "id_token") : std::string();
	if (id_token.empty()) throw AppError(401, "Google did not return an ID token");
	return verify_id_token(external, id_token, {config.google.client_id, request.at("nonce").get<std::string>(), domains},
	                       core::now_ms());
}

} // namespace cr::app::google

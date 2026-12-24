// Domain: oidc-provider
// @spec OIDC Provider (Cernere を IdP とする OpenID Connect) / 4. claims
#include "app/oidc_scopes.hpp"

#include <algorithm>
#include <regex>
#include <stdexcept>
#include <utility>

#include "lapilli/text.hpp"
#include "lapilli/url.hpp"

namespace cr::app::oidc {

namespace {

bool is_space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

// 正規表現の /[\s\\#]/u に当たる文字。ASCII 以外を含む URL は host の検査で落ちるので、残りは制御文字ごと断る。
bool has_unsafe_character(std::string_view text) {
	return std::ranges::any_of(text, [](char c) {
		const auto u = static_cast<unsigned char>(c);
		return u <= 0x20 || u >= 0x7f || c == '\\' || c == '#';
	});
}

} // namespace

const Strings& supported_scopes() {
	static const Strings scopes{"openid", "email", "profile"};
	return scopes;
}

bool contains(const Strings& list, std::string_view item) { return std::ranges::find(list, item) != list.end(); }

Strings string_list(const Json& value) {
	Strings out;
	if (!value.is_array()) return out;
	for (const auto& item : value) {
		if (item.is_string()) out.push_back(item.get<std::string>());
	}
	return out;
}

Strings split_scope(std::string_view raw) {
	Strings out;
	std::string word;
	for (const char c : raw) {
		if (!is_space(c)) {
			word += c;
		} else if (!word.empty()) {
			out.push_back(std::exchange(word, {}));
		}
	}
	if (!word.empty()) out.push_back(std::move(word));
	return out;
}

Strings parse_scope(std::string_view raw) {
	auto out = split_scope(raw);
	std::erase_if(out, [](const auto& scope) { return !contains(supported_scopes(), scope); });
	return out;
}

Json build_claims(const ClaimUser& user, const Strings& scope, const std::string& issuer) {
	Json claims = Json::object();
	claims["sub"] = user.id;
	if (contains(scope, "email")) {
		if (user.email && !user.email->empty()) {
			claims["email"] = *user.email;
			claims["email_verified"] = user.verified_identity;
		} else {
			const auto url = lapilli::url::parse(issuer);
			if (!url) throw std::runtime_error("CERNERE_OIDC_ISSUER is not a URL");
			claims["cr_access_email"] = user.id + "@users." + url->hostname;
		}
	}
	if (contains(scope, "profile")) {
		const auto put = [&claims](const char* name, const std::optional<std::string>& value) {
			if (value && !value->empty()) claims[name] = *value;
		};
		put("name", user.display_name);
		put("preferred_username", user.login);
		put("picture", user.avatar_url);
	}
	return claims;
}

Json discovery(const std::string& issuer) {
	const auto list = [](std::initializer_list<const char*> items) {
		Json out = Json::array();
		for (const char* item : items) out.push_back(item);
		return out;
	};
	Json d = Json::object();
	d["issuer"] = issuer;
	d["authorization_endpoint"] = issuer + "/oidc/authorize";
	d["token_endpoint"] = issuer + "/oidc/token";
	d["userinfo_endpoint"] = issuer + "/oidc/userinfo";
	d["jwks_uri"] = issuer + "/.well-known/jwks.json";
	d["response_types_supported"] = list({"code"});
	d["registration_endpoint"] = issuer + "/oidc/register";
	d["introspection_endpoint"] = issuer + "/oidc/introspect";
	d["introspection_endpoint_auth_methods_supported"] = list({"client_secret_basic", "client_secret_post"});
	d["revocation_endpoint"] = issuer + "/oidc/revoke";
	d["revocation_endpoint_auth_methods_supported"] = list({"client_secret_basic", "client_secret_post", "none"});
	d["mcp_refresh_challenge_endpoint"] = issuer + mcp_challenge_path;
	d["grant_types_supported"] = list({"authorization_code", "refresh_token"});
	d["subject_types_supported"] = list({"public"});
	d["id_token_signing_alg_values_supported"] = list({"RS256"});
	d["scopes_supported"] = list({"openid", "email", "profile"});
	d["token_endpoint_auth_methods_supported"] = list({"client_secret_basic", "client_secret_post", "none"});
	d["code_challenge_methods_supported"] = list({"S256"});
	d["claims_supported"] = list({"sub", "iss", "aud", "exp", "iat", "nonce", "auth_time", "amr", "cr_user_id", "cr_auth_revision",
	                              "cr_connection_revision", "cr_project", "cr_organization", "cr_organization_role", "email",
	                              "email_verified", "cr_access_email", "name", "preferred_username", "picture"});
	return d;
}

bool is_mcp_permission(std::string_view key) {
	static const std::regex shape("[a-z][a-z0-9_-]*:[a-z][a-z0-9_-]*:[a-z][a-z0-9_-]*");
	return key.size() <= 1024 && std::regex_match(key.begin(), key.end(), shape);
}

Strings effective_permissions(const Strings& requested, const Strings& allowed, const Strings& consented) {
	Strings out;
	for (const auto& key : requested) {
		if (contains(allowed, key) && contains(consented, key) && !contains(out, key)) out.push_back(key);
	}
	return out;
}

bool is_mcp_resource(std::string_view resource) {
	if (resource.size() > 2048 || has_unsafe_character(resource)) return false;
	const auto url = lapilli::url::parse(resource);
	return url && url->protocol == "https:" && url->username.empty() && url->password.empty();
}

bool allowed_dcr_redirect(const std::string& uri, const std::set<std::string>& hosts) {
	if (uri.size() > 2048 || has_unsafe_character(uri)) return false;
	static const std::regex shape(R"(https?://([a-z0-9.-]+)(:[0-9]+)?([/?].*)?)", std::regex::icase);
	std::smatch match;
	if (!std::regex_match(uri, match, shape)) return false;
	const auto url = lapilli::url::parse(uri);
	// 書かれた host が正規化後と同じこと (127.1 や %63laude.ai のような別名を通さない)。
	if (!url || lapilli::text::ascii_lower(match[1].str()) != url->hostname || !hosts.contains(url->hostname)) return false;
	return url->protocol == "https:" || url->hostname == "localhost" || url->hostname == "127.0.0.1";
}

std::string append_query(const std::string& base, const std::vector<std::pair<std::string, std::string>>& params) {
	auto url = lapilli::url::parse(base);
	if (!url) throw std::runtime_error("Invalid redirect URL");
	// 何も設定しなければ query は書かれたまま (設定すると全体が書き直される)。
	if (std::ranges::all_of(params, [](const auto& item) { return item.second.empty(); })) return url->href();
	auto list = lapilli::url::parse_query(url->search);
	for (const auto& [name, value] : params) {
		if (value.empty()) continue;
		// URLSearchParams#set: 最初の 1 つを置き換え、残りを消す。無ければ末尾に足す。
		const auto first = std::ranges::find_if(list, [&](const auto& item) { return item.first == name; });
		if (first == list.end()) {
			list.emplace_back(name, value);
			continue;
		}
		first->second = value;
		const auto keep = std::distance(list.begin(), first);
		std::ptrdiff_t index = 0;
		std::erase_if(list, [&](const auto& item) { return index++ != keep && item.first == name; });
	}
	url->search = "?" + lapilli::url::serialize_query(list);
	return url->href();
}

} // namespace cr::app::oidc

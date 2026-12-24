// Domain: oidc-provider
// @spec OIDC Provider (Cernere を IdP とする OpenID Connect) / 3. フロー詳細
#include "app/oidc.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <stdexcept>
#include <utility>

#include "app/auth_code.hpp"
#include "app/command_util.hpp"
#include "app/consent_flow.hpp"
#include "app/enterprise_policy.hpp"
#include "app/federation.hpp"
#include "app/input_uuid.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"

namespace cr::app::oidc {

namespace {

namespace url = lapilli::url;

std::string new_id() { return lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(24)); }

std::string request_key(const std::string& id) { return "oidc:req:" + id; }
std::string code_key(const std::string& code) { return "oidc:code:" + code; }
std::string access_key(const std::string& token) { return "oidc:at:" + token; }

// 鍵は base64url の乱数だけ。違う形の値で Redis を引かない。
bool is_id(const std::string& id) {
	return id.size() == 32 && std::ranges::all_of(id, [](char c) {
		       return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
	       });
}

std::string put(io::Redis& redis, std::string (*key)(const std::string&), const Json& record, std::int64_t ttl) {
	const std::string id = new_id();
	redis.set_ex(key(id), lapilli::json::stringify(record), ttl);
	return id;
}

std::optional<Json> parsed(const std::optional<std::string>& raw) {
	if (!raw) return std::nullopt;
	return lapilli::json::parse(*raw);
}

std::string text(const Json& record, const char* key) {
	const Json* value = cmd::field(record, key);
	return value != nullptr && value->is_string() ? value->get<std::string>() : std::string();
}

void set_text(Json& record, const char* key, const std::optional<std::string>& value) {
	if (value) record[key] = *value;
}

/** record の項目。無ければ null。 */
Json value_or_null(const Json& record, const char* key) {
	const Json* value = cmd::field(record, key);
	return value == nullptr ? Json(nullptr) : *value;
}

enterprise::Requirement requirement_of(const Json& request) {
	enterprise::Requirement r;
	r.created_at_ms = static_cast<std::int64_t>(lapilli::json::js_number_value(request.at("createdAtMs")));
	r.force_reauth = request.at("forceReauth") == true;
	if (const Json* max_age = cmd::field(request, "maxAge")) r.max_age = static_cast<std::int64_t>(lapilli::json::js_number_value(*max_age));
	return r;
}

mcp::Binding binding_of(const Json& record) {
	return {text(record, "connectorId"), text(record, "projectKey"), text(record, "resource")};
}

/** loadClaimUser: sub は連携番号、名前やメールは主のアカウントのもの。 */
std::optional<ClaimUser> load_claim_user(io::Database& db, const std::string& user_id) {
	const auto resolved = resolve_service_subject(db, user_id);
	const auto rows = db.query("SELECT email, display_name, login, avatar_url, (coalesce(google_id, '') <> '' OR github_id IS NOT NULL) "
	                           "FROM users WHERE id = $1 LIMIT 1",
	                           {resolved.primary_user_id});
	if (rows.empty()) return std::nullopt;
	const auto& row = rows.rows[0];
	return ClaimUser{resolved.subject, row[0], row[1], row[2], row[3], row[4] == io::PgValue("t")};
}

/** 認証の時刻と方法 (auth_time・amr・cr_auth_revision)。 */
void add_authentication_claims(Json& claims, const Json& evidence) {
	if (evidence.is_null()) return;
	claims["auth_time"] = evidence.at("authTime");
	claims["amr"] = evidence.at("amr");
	claims["cr_auth_revision"] = evidence.at("revision");
}

/** max_age: 10 進の数字だけで、Number.isSafeInteger に収まるもの。 */
std::optional<std::int64_t> parse_max_age(const std::string& raw) {
	std::int64_t value = 0;
	const auto [end, error] = std::from_chars(raw.data(), raw.data() + raw.size(), value);
	if (raw.empty() || raw[0] == '-' || error != std::errc() || end != raw.data() + raw.size() || value > 9007199254740991LL) return std::nullopt;
	return value;
}

std::string joined(const Strings& items) {
	std::string out;
	for (const auto& item : items) out += (out.empty() ? "" : " ") + item;
	return out;
}

} // namespace

Authorization create_authorization(Provider& p, const url::QueryList& query) {
	const auto get = [&query](const char* name) { return url::query_get(query, name); };
	const std::string client_id = get("client_id").value_or(""), redirect_uri = get("redirect_uri").value_or("");
	if (client_id.empty()) throw AppError(400, "client_id is required");
	const auto client = find_client(p.db, client_id);
	if (!client || !client->active) throw AppError(400, "Unknown or inactive client_id");
	if (redirect_uri.empty()) throw AppError(400, "redirect_uri is required");
	if (!client->allows_redirect(redirect_uri)) throw AppError(400, "redirect_uri does not match any registered URI");

	// ここから先の誤りは redirect_uri へ返す (RFC 6749 §4.1.2.1)。
	const auto state = get("state");
	const auto fail = [&](const char* error, const char* description = "") {
		return Authorization{"", append_query(redirect_uri, {{"error", error}, {"error_description", description}, {"state", state.value_or("")}})};
	};
	if (get("response_type").value_or("") != "code") return fail("unsupported_response_type", "only response_type=code is supported");

	const std::string raw_scope = get("scope").value_or("");
	const Strings requested = parse_scope(raw_scope);
	const auto resource = get("resource"), project_key = get("target_project_key"), device_id = get("device_id");
	const bool use_mcp = client->mcp_only || project_key || (resource && !contains(requested, "openid"));
	Strings scope;
	Json mcp;
	if (use_mcp) {
		const auto connector = resource && !resource->empty() && url::query_get_all(query, "resource").size() == 1
		                           ? mcp::select_connector(p.db, client_id, *resource, project_key)
		                           : std::nullopt;
		if (!connector) return fail("invalid_target");
		if (device_id && !is_input_uuid(*device_id)) return fail("invalid_request");
		Strings permissions = split_scope(raw_scope);
		std::erase_if(permissions, [](const auto& key) { return !is_mcp_permission(key); });
		scope = effective_permissions(permissions, connector->allowed_permissions, permissions);
		if (scope.empty()) return fail("invalid_scope");
		mcp = Json{{"connectorId", connector->id}, {"projectKey", connector->project_key}, {"resource", connector->resource}};
		set_text(mcp, "deviceId", device_id);
	} else {
		if (!contains(requested, "openid")) return fail("invalid_scope", "the 'openid' scope is required");
		scope = requested;
		std::erase_if(scope, [&client](const auto& item) { return !contains(client->scopes, item); });
	}

	const auto challenge = get("code_challenge"), challenge_method = get("code_challenge_method");
	const bool pkce = use_mcp || client->auth_method == "none" || (challenge && !challenge->empty()) || (challenge_method && !challenge_method->empty());
	if (pkce && (challenge_method != "S256" || !is_pkce_s256_challenge(std::string_view(challenge ? *challenge : "")))) {
		return fail("invalid_request", "only S256 code_challenge_method is supported");
	}

	const Strings prompts = [&] {
		Strings out;
		const std::string raw = get("prompt").value_or("");
		for (std::size_t from = 0; from <= raw.size();) {
			const auto to = std::min(raw.find(' ', from), raw.size());
			if (to > from) out.push_back(raw.substr(from, to - from));
			from = to + 1;
		}
		return out;
	}();
	const Strings known_prompts{"none", "login", "consent", "select_account"};
	const auto raw_max_age = get("max_age");
	const auto max_age = raw_max_age ? parse_max_age(*raw_max_age) : std::nullopt;
	if (std::ranges::any_of(prompts, [&](const auto& prompt) { return !contains(known_prompts, prompt); }) ||
	    (contains(prompts, "none") && prompts.size() > 1) || (raw_max_age && !max_age)) {
		return fail("invalid_request");
	}
	// 黙って承認する仕組みは無い。prompt=none で画面を開いてはならない。
	if (contains(prompts, "none")) return fail("interaction_required");

	Json record = Json::object();
	record["createdAtMs"] = core::now_ms();
	record["forceReauth"] = contains(prompts, "login") || contains(prompts, "select_account") || max_age == 0;
	if (max_age) record["maxAge"] = *max_age;
	record["clientId"] = client_id;
	record["redirectUri"] = redirect_uri;
	record["scope"] = scope;
	set_text(record, "state", state);
	set_text(record, "nonce", get("nonce"));
	set_text(record, "codeChallenge", challenge);
	set_text(record, "codeChallengeMethod", challenge_method);
	if (use_mcp) record["mcp"] = mcp;
	return {put(p.redis, request_key, record, auth_request_ttl), ""};
}

std::optional<Json> consent_info(Provider& p, const std::string& request_id, const std::optional<Json>& claims) {
	if (!is_id(request_id)) return std::nullopt;
	const auto request = parsed(p.redis.get(request_key(request_id)));
	if (!request) return std::nullopt;
	const std::string client_id = text(*request, "clientId"), redirect_uri = text(*request, "redirectUri");
	const auto client = find_client(p.db, client_id);
	if (!client || !client->active || !client->allows_redirect(redirect_uri)) return std::nullopt;
	const Json* binding = cmd::field(*request, "mcp");
	const auto connector = binding != nullptr ? mcp::current_connector(p.db, binding_of(*binding), client_id) : std::nullopt;
	if (binding != nullptr && !connector) return std::nullopt;
	std::string message;
	if (claims) {
		const auto requirement = requirement_of(*request);
		try {
			enterprise::check_oidc_authentication(p.db, client_id, text(*claims, "sub"), value_or_null(*claims, "authentication"), &requirement);
		} catch (const AppError& e) {
			if (e.status() != 401) throw;
			message = e.what();
		}
	}
	const auto scope = string_list(request->at("scope"));
	Json out = Json::object();
	out["clientName"] = client->name;
	out["scopes"] = request->at("scope");
	out["redirectUri"] = redirect_uri;
	out["reauthenticationRequired"] = !claims || !message.empty();
	if (!message.empty()) out["authenticationMessage"] = message;
	out["consent"] = connector ? Json(nullptr)
	                           : oidc_consent_info(p.db, client_id, claims ? resolve_service_subject(p.db, text(*claims, "sub")).subject : std::string());
	if (connector) {
		out["mcp"] = Json{{"projectKey", connector->project_key},
		                  {"resource", connector->resource},
		                  {"permissions", effective_permissions(scope, connector->allowed_permissions, scope)}};
	}
	return out;
}

Json approve(Provider& p, const std::string& request_id, const Json& claims, const std::optional<Json>& recommended,
             const std::optional<Strings>& mcp_permissions) {
	const std::string user_id = text(claims, "sub");
	assert_user_session_current(p.db, p.config, claims);
	// 外の RP へ身元を渡すのは、許可済みの利用者だけ (連携していれば主の許可状態)。
	const std::string subject = require_service_access(p.db, user_id).subject;
	const auto request = is_id(request_id) ? parsed(p.redis.get(request_key(request_id))) : std::nullopt;
	if (!request) throw AppError(400, "Invalid or expired authorization request");
	const std::string client_id = text(*request, "clientId"), redirect_uri = text(*request, "redirectUri");
	const auto client = find_client(p.db, client_id);
	if (!client || !client->active || !client->allows_redirect(redirect_uri)) throw AppError(403, "OIDC client changed");
	const auto requirement = requirement_of(*request);
	const Json grant = enterprise::check_oidc_authentication(p.db, client_id, user_id, value_or_null(claims, "authentication"), &requirement);

	Strings scope = string_list(request->at("scope"));
	Json mcp;
	if (const Json* binding = cmd::field(*request, "mcp")) {
		const auto connector = mcp::current_connector(p.db, binding_of(*binding), client_id);
		// 企業接続には別のセッションの寿命と claims がある。
		if (!connector || !grant.is_null()) throw AppError(403, "MCP authorization is unavailable for this client");
		const Json* epoch = cmd::field(claims, "authEpoch");
		const std::string device_id = text(*binding, "deviceId");
		if (!device_id.empty() && !mcp::read_device(p.db, p.config, device_id, user_id, connector->project_key,
		                                            epoch == nullptr ? 0 : static_cast<std::int64_t>(lapilli::json::js_number_value(*epoch)))) {
			throw AppError(403, "MCP device is not available for this user");
		}
		scope = effective_permissions(scope, connector->allowed_permissions, mcp_permissions.value_or(Strings{}));
		if (scope.empty()) throw AppError(400, "Select at least one MCP permission");
		mcp = *binding;
		mcp["subject"] = subject;
	} else {
		// 同意は連携番号で持つ。断った scope はコードに載せない。
		scope = settle_oidc_consent(p.db, p.redis, client_id, subject, scope, recommended);
	}
	if (!p.redis.getdel(request_key(request_id))) throw AppError(400, "Authorization request already used");

	Json record = Json::object();
	record["clientId"] = client_id;
	record["redirectUri"] = redirect_uri;
	record["scope"] = scope;
	for (const char* key : {"nonce", "codeChallenge"}) {
		if (const Json* value = cmd::field(*request, key)) record[key] = *value;
	}
	record["userId"] = user_id;
	record["authorization"] = claims;
	if (!grant.is_null()) record["enterprise"] = grant;
	if (!mcp.is_null()) record["mcp"] = mcp;
	const std::string code = put(p.redis, code_key, record, auth_code_ttl);
	return Json{{"redirectTo", append_query(redirect_uri, {{"code", code}, {"state", text(*request, "state")}})}};
}

Json deny(Provider& p, const std::string& request_id) {
	const auto request = is_id(request_id) ? parsed(p.redis.getdel(request_key(request_id))) : std::nullopt;
	if (!request) throw AppError(400, "Invalid or expired authorization request");
	return Json{{"redirectTo", append_query(text(*request, "redirectUri"), {{"error", "access_denied"},
	                                                                        {"error_description", "the user denied the authorization request"},
	                                                                        {"state", text(*request, "state")}})}};
}

Json exchange_token(Provider& p, const TokenRequest& request) {
	mcp::Context mcp_context{p.db, p.redis, p.config};
	if (request.grant_type == "refresh_token") return mcp::rotate_tokens(mcp_context, authenticate_client(p.db, request.client).client_id, request.mcp);
	if (request.grant_type != "authorization_code") {
		throw OAuthError("unsupported_grant_type", "Supported grants are authorization_code and refresh_token");
	}
	if (!request.code || request.code->empty()) throw OAuthError("invalid_request", "code is required");
	const auto client = authenticate_client(p.db, request.client);

	const auto refuse = [](const char* description) { return OAuthError("invalid_grant", description); };
	const auto record = is_id(*request.code) ? parsed(p.redis.getdel(code_key(*request.code))) : std::nullopt;
	if (!record) throw refuse("code is invalid, expired, or already used");
	const std::string user_id = text(*record, "userId");
	const Json authorization = value_or_null(*record, "authorization");
	if (!authorization.is_object() || user_id.empty() || text(authorization, "sub") != user_id) throw refuse("Session provenance is unavailable");
	// DB の障害まで失効と呼ばない (Node 版はどちらも invalid_grant にしていた)。
	try {
		assert_user_session_current(p.db, p.config, authorization);
		require_service_access(p.db, user_id);
	} catch (const AppError&) {
		throw refuse("Authorizing session was revoked");
	}
	if (text(*record, "clientId") != client.client_id) throw refuse("code was issued to a different client");
	const std::string redirect_uri = text(*record, "redirectUri");
	if (redirect_uri.empty() || request.redirect_uri != redirect_uri) throw refuse("redirect_uri mismatch");
	if (!client.allows_redirect(redirect_uri)) throw refuse("client redirect changed");
	const Json grant = value_or_null(*record, "enterprise");
	const Json evidence = value_or_null(authorization, "authentication");
	try {
		enterprise::check_oidc_authentication(p.db, client.client_id, user_id, evidence, nullptr, grant);
	} catch (const AppError&) {
		throw refuse("authentication expired or authorization changed");
	}

	const bool for_mcp = record->contains("mcp");
	const std::string challenge = text(*record, "codeChallenge");
	if (for_mcp && challenge.empty()) throw refuse("PKCE is required");
	if (!challenge.empty()) {
		if (!request.code_verifier || request.code_verifier->empty()) throw refuse("code_verifier is required");
		if (!verify_pkce_s256(*request.code_verifier, challenge)) throw refuse("PKCE verification failed");
	}
	if (for_mcp) return mcp::issue_tokens(mcp_context, *record, request.mcp);
	if (client.mcp_only || client.auth_method == "none") throw refuse("MCP authorization is required");

	const auto user = load_claim_user(p.db, user_id);
	if (!user) throw refuse("user no longer exists");
	// 承認のあとに取り消した項目は渡さない。
	const auto scope = without_denied_scopes(p.db, client.client_id, user->id, string_list(record->at("scope")));
	const std::int64_t now = core::now_ms() / 1000;
	std::int64_t ttl = std::min(access_token_ttl, id_token_ttl);
	if (!grant.is_null()) ttl = std::min(ttl, static_cast<std::int64_t>(lapilli::json::js_number_value(grant.at("expiresAt"))) - now);
	if (ttl <= 0) throw refuse("authentication expired");

	Json claims = build_claims(*user, scope, p.config.oidc_issuer);
	claims["iss"] = p.config.oidc_issuer;
	claims["aud"] = client.client_id;
	add_authentication_claims(claims, evidence);
	enterprise::add_enterprise_claims(claims, grant);
	if (!grant.is_null()) claims["cr_user_id"] = user->id;
	if (const Json* nonce = cmd::field(*record, "nonce")) claims["nonce"] = *nonce;

	// access token は、アカウントのセッション (authorization.sub) に結び付ける。連携番号は claims の側だけ。
	Json access = Json::object();
	access["authorization"] = authorization;
	access["userId"] = user_id;
	access["clientId"] = client.client_id;
	access["scope"] = scope;
	if (!grant.is_null()) access["enterprise"] = grant;

	Json out = Json::object();
	out["access_token"] = put(p.redis, access_key, access, ttl);
	out["token_type"] = "Bearer";
	out["expires_in"] = ttl;
	out["id_token"] = p.keys.sign(claims, now, ttl);
	out["scope"] = joined(scope);
	p.db.query("UPDATE oidc_clients SET last_used_at = now() WHERE client_id = $1", {client.client_id});
	return out;
}

Json userinfo(Provider& p, const std::optional<std::string>& access_token) {
	if (!access_token || access_token->empty()) throw AppError(401, "missing access token");
	const auto record = is_id(*access_token) ? parsed(p.redis.get(access_key(*access_token))) : std::nullopt;
	if (!record) throw AppError(401, "invalid or expired access token");
	const std::string user_id = text(*record, "userId"), client_id = text(*record, "clientId");
	const Json authorization = value_or_null(*record, "authorization");
	if (!authorization.is_object() || user_id.empty() || text(authorization, "sub") != user_id) throw AppError(401, "Session provenance is unavailable");
	assert_user_session_current(p.db, p.config, authorization);
	require_service_access(p.db, user_id);
	const auto client = find_client(p.db, client_id);
	if (!client || !client->active) throw AppError(401, "OIDC client is disabled");
	const Json grant = value_or_null(*record, "enterprise");
	const Json evidence = value_or_null(authorization, "authentication");
	enterprise::check_oidc_authentication(p.db, client_id, user_id, evidence, nullptr, grant);
	const auto user = load_claim_user(p.db, user_id);
	if (!user) throw AppError(401, "user no longer exists");
	const auto scope = without_denied_scopes(p.db, client_id, user->id, string_list(record->at("scope")));
	Json claims = build_claims(*user, scope, p.config.oidc_issuer);
	enterprise::add_enterprise_claims(claims, grant);
	if (!grant.is_null()) claims["cr_user_id"] = user->id;
	add_authentication_claims(claims, evidence);
	return claims;
}

} // namespace cr::app::oidc

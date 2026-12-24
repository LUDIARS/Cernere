// Domain: authentication
// @implements SPEC-COMPOSITE-PROJECT-PKCE
#include "app/auth_code.hpp"

#include <algorithm>
#include <regex>
#include <set>

#include "app/project_dispatch.hpp"
#include "app/session_store.hpp"
#include "app/user_session.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/url.hpp"

namespace cr::app {

namespace {

bool is_b64url_char(char c) {
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}

// /^[A-Za-z0-9_-]{43}$/
bool is_code_shape(std::string_view s) { return s.size() == 43 && std::all_of(s.begin(), s.end(), is_b64url_char); }

// /^[A-Za-z0-9._~-]{43,128}$/
bool is_verifier_shape(std::string_view s) {
	if (s.size() < 43 || s.size() > 128) return false;
	return std::all_of(s.begin(), s.end(), [](char c) { return is_b64url_char(c) || c == '.' || c == '~'; });
}

bool non_empty_string(const Json& o, const char* key) {
	const auto it = o.find(key);
	return it != o.end() && it->is_string() && !it->get_ref<const std::string&>().empty();
}

// new URL(x).origin === x
bool is_canonical_origin(const std::string& s) {
	const auto u = lapilli::url::parse(s);
	return u && u->origin() == s;
}

bool valid_binding(const Json& b) {
	if (!b.is_object()) return false;
	const auto aud = b.find("audience");
	if (aud == b.end() || !aud->is_string()) return false;
	const auto& a = aud->get_ref<const std::string&>();
	if (a == "kiosk") return non_empty_string(b, "projectKey");
	if (a != "service" && a != "cernere") return false;
	const auto origin = b.find("origin");
	const auto challenge = b.find("codeChallenge");
	if (origin == b.end() || !origin->is_string() || challenge == b.end() || !is_pkce_s256_challenge(*challenge)) return false;
	if (!is_canonical_origin(origin->get<std::string>())) return false;
	return a == "cernere" || non_empty_string(b, "projectKey");
}

std::optional<Json> parse_record(const std::string& raw) {
	const auto v = lapilli::json::try_parse(raw);
	if (!v || !v->is_object()) return std::nullopt;
	const auto version = v->find("version");
	if (version == v->end() || !version->is_number() || *version != 1) return std::nullopt;
	const auto binding = v->find("binding");
	if (binding == v->end() || !valid_binding(*binding)) return std::nullopt;
	const auto subject = v->find("subject");
	if (subject == v->end() || !subject->is_object() || !non_empty_string(*subject, "sub")) return std::nullopt;
	const auto role = subject->find("role");
	if (role == subject->end() || !role->is_string()) return std::nullopt;
	const auto epoch = subject->find("authEpoch");
	if (epoch == subject->end() || !core::jwt::is_js_safe_integer(*epoch) || epoch->get<std::int64_t>() < 0) return std::nullopt;
	return *v;
}

} // namespace

bool is_pkce_s256_challenge(std::string_view value) {
	if (!is_code_shape(value)) return false;
	const auto raw = lapilli::crypto::base64url_decode(value);
	return raw && lapilli::crypto::base64url_encode(*raw) == value;
}

bool is_pkce_s256_challenge(const Json& value) {
	return value.is_string() && is_pkce_s256_challenge(std::string_view(value.get_ref<const std::string&>()));
}

bool verify_pkce_s256(std::string_view code_verifier, std::string_view code_challenge) {
	if (!is_verifier_shape(code_verifier) || !is_pkce_s256_challenge(code_challenge)) return false;
	const std::string computed = lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(code_verifier));
	return lapilli::crypto::constant_time_equal(computed, code_challenge);
}

std::optional<Json> consume_auth_code(io::Redis& redis, std::string_view code, const AuthCodeExpectation& expected) {
	if (!is_code_shape(code)) return std::nullopt;
	// どの受け口も同じ鍵を GETDEL で使い切る。合わない試みでも code は消える。
	const auto raw = redis.getdel("authcode:" + std::string(code));
	if (!raw) return std::nullopt;
	auto record = parse_record(*raw);
	if (!record) return std::nullopt;
	const Json& b = (*record)["binding"];
	const std::string aud = b["audience"].get<std::string>();
	if (aud != expected.audience) return std::nullopt;
	if (aud == "kiosk") {
		return b["projectKey"] == expected.project_key ? record : std::nullopt;
	}
	if (!verify_pkce_s256(expected.code_verifier, b["codeChallenge"].get<std::string>())) return std::nullopt;
	if (aud == "service") return b["projectKey"] == expected.project_key ? record : std::nullopt;
	return b["origin"] == expected.origin ? record : std::nullopt;
}

std::string issue_auth_code(io::Redis& redis, const Json& binding, const Json& subject) {
	Json record = Json::object();
	record["version"] = 1;
	record["binding"] = binding;
	record["subject"] = subject;
	const std::string text = record.dump();
	if (!parse_record(text)) throw std::runtime_error("Invalid authorization code binding");
	const std::string code = lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32));
	redis.set_ex("authcode:" + code, text, composite_auth_code_ttl_seconds);
	return code;
}

bool is_origin_allowed(std::string_view target, const std::vector<std::string>& allowed_origins) {
	if (target.empty()) return false;
	const auto u = lapilli::url::parse(target);
	if (!u || !u->username.empty() || !u->password.empty()) return false;
	const std::string origin = u->origin();
	return origin != "null" && std::find(allowed_origins.begin(), allowed_origins.end(), origin) != allowed_origins.end();
}

bool is_composite_origin(const Json& value, std::string_view project_key, bool development) {
	if (!value.is_string()) return false;
	const auto& s = value.get_ref<const std::string&>();
	const auto u = lapilli::url::parse(s);
	if (!u || u->origin() != s || !u->username.empty() || !u->password.empty() || u->hostname.find('*') != std::string::npos) {
		return false;
	}
	static const std::regex ipv4_loopback(R"(^127(?:\.\d{1,3}){3}$)");
	const auto& h = u->hostname;
	const bool loopback = h == "localhost" || h.ends_with(".localhost") || h == "[::1]" ||
	                      std::regex_match(h, ipv4_loopback);
	if (development && project_key == "cernere-test") return u->protocol == "https:" || u->protocol == "http:";
	return u->protocol == "https:" && !loopback;
}

std::vector<std::string> declared_composite_origins(const Json& definition, std::string_view project_key, bool development) {
	if (!definition.is_object()) return {};
	const auto it = definition.find("composite_origins");
	if (it == definition.end() || !it->is_array()) return {};
	std::vector<std::string> out;
	for (const auto& o : *it) {
		if (!is_composite_origin(o, project_key, development)) return {};
		const auto& s = o.get_ref<const std::string&>();
		if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
	}
	return out;
}

CompositeProject project_composite_target(io::Database& db, const Config& config, const std::string& client_id,
                                          std::string_view target) {
	const auto rows = db.query(
	    "SELECT key, client_id, is_active, schema_definition::text AS schema_definition FROM managed_projects "
	    "WHERE client_id = $1 LIMIT 1",
	    {client_id});
	if (rows.empty() || rows.at(0, "is_active") != std::optional<std::string>("t")) {
		throw AppError(401, "Invalid Composite destination");
	}
	CompositeProject p;
	p.key = *rows.at(0, "key");
	p.client_id = *rows.at(0, "client_id");
	const auto raw = rows.at(0, "schema_definition");
	p.schema_definition = raw ? lapilli::json::parse(*raw) : Json(nullptr);
	if (!is_origin_allowed(target, declared_composite_origins(p.schema_definition, p.key, config.is_development))) {
		throw AppError(401, "Invalid Composite destination");
	}
	return p;
}

std::string registered_hub_url(const Json& definition, std::string_view project_key, bool development) {
	const Json value = definition.is_object() && definition.contains("hub_url") ? definition["hub_url"] : Json(nullptr);
	if (!is_composite_origin(value, project_key, development)) throw std::runtime_error("Composite hub_url is not registered");
	return value.get<std::string>();
}

std::string create_composite_grant(io::Redis& redis, Json input) {
	const std::string id = random_uuid();
	input["version"] = 1;
	input["issuedAt"] = core::now_ms();
	redis.set_ex("composite-grant:" + id, input.dump(), composite_grant_ttl_seconds);
	return id;
}

bool is_cernere_frontend_origin(const Config& config, std::string_view origin) {
	if (origin.empty()) return false;
	const auto a = lapilli::url::parse(origin);
	const auto b = lapilli::url::parse(config.frontend_url);
	return a && b && a->origin() == b->origin();
}

Json declared_service_scopes(const Json& def) {
	static const std::regex scope_re("^[a-z][a-z0-9-]*:[a-z][a-z0-9-]*$");
	std::set<std::string> scopes;
	if (def.is_object()) {
		const auto it = def.find("service_scopes");
		if (it != def.end() && it->is_array()) {
			for (const auto& v : *it) {
				if (!v.is_string()) continue;
				const auto& s = v.get_ref<const std::string&>();
				if (s.size() <= 64 && std::regex_match(s, scope_re)) scopes.insert(s);
			}
		}
	}
	Json out = Json::array();
	for (const auto& s : scopes) out.push_back(s);
	return out;
}

Json declared_service_scopes(const io::PgValue& raw_definition) {
	return declared_service_scopes(raw_definition ? lapilli::json::parse(*raw_definition) : Json(nullptr));
}

ExportPrincipal require_export_auth(io::Database& db, const Config& config, const std::string& auth_header,
                                    const std::string& scope) {
	const auto token = core::jwt::extract_bearer(auth_header);
	if (!token) throw AppError(401, "Unauthorized: missing bearer token");
	const std::int64_t now = core::now_ms() / 1000;
	// (2) project token を先に試す。署名が通っても、無効化・入れ替え済みの世代は拒否する。
	if (const auto claims = verify_project_token_claims(config, *token, now)) {
		if (!is_current_project_credential(db, claims->client_id, claims->project_key, claims->credential_generation)) {
			throw AppError(401, "Unauthorized: project credential is inactive or rotated");
		}
		const auto rows = db.query("SELECT schema_definition::text AS schema_definition FROM managed_projects WHERE client_id = $1 LIMIT 1",
		                           {claims->client_id});
		const Json scopes = declared_service_scopes(rows.empty() ? io::PgValue{} : rows.at(0, "schema_definition"));
		if (std::find(scopes.begin(), scopes.end(), Json(scope)) == scopes.end()) {
			throw AppError(403, "Forbidden: scope " + scope + " is required");
		}
		return ExportPrincipal{"project", claims->client_id, claims->project_key};
	}
	// (1) 利用者: accessToken を確かめ、有効な role が admin か。
	const Json payload = verify_user_token(db, config, *token, now);
	const auto sub = payload.find("sub");
	if (sub == payload.end() || !sub->is_string()) throw AppError(401, "Unauthorized: invalid bearer token");
	if (!is_effective_admin(db, sub->get<std::string>())) throw AppError(403, "Forbidden: admin role is required");
	return ExportPrincipal{"admin", sub->get<std::string>(), ""};
}

} // namespace cr::app

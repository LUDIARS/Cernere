// Domain: enterprise-authentication
// @implements SPEC-ENTERPRISE-ASSERTION
// @implements SPEC-ENTERPRISE-SESSION
#include "app/enterprise_session.hpp"

#include <algorithm>
#include <array>
#include <regex>

#include "app/auth_http.hpp"
#include "app/command_util.hpp"
#include "app/input_uuid.hpp"
#include "core/rs256.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"

namespace cr::app::enterprise {

namespace {

constexpr std::int64_t clock_skew = 60;

std::string text(const Json& object, const char* key) {
	const Json* value = cmd::field(object, key);
	return value != nullptr && value->is_string() ? value->get<std::string>() : std::string();
}

std::int64_t integer(const Json& value) { return static_cast<std::int64_t>(lapilli::json::js_number_value(value)); }

// ── ces_ token (Redis に、token の hash を鍵にして置く) ──────

std::string session_key(const std::string& token) {
	static const std::regex shape("ces_[A-Za-z0-9_-]{43}");
	if (token.size() != 47 || !std::regex_match(token, shape)) throw AppError(401, "Invalid enterprise session");
	return "enterprise-session:" + lapilli::crypto::sha256_hex(token);
}

/** enterpriseSessionSchema: 項目がちょうど揃い、型が合うこと。 */
bool valid_record(const Json& r) {
	static constexpr std::array<const char*, 12> keys = {"userId", "projectKey", "organizationId", "connectionRevision", "identityRevision", "subjectHash",
	                                                     "organizationRole", "memberJoinedAt", "authenticationRevision", "authTime", "amr", "expiresAt"};
	if (!r.is_object() || r.size() != keys.size() || !std::all_of(keys.begin(), keys.end(), [&r](const char* key) { return r.contains(key); })) return false;
	for (const char* key : {"userId", "organizationId", "connectionRevision", "identityRevision"}) {
		if (!is_input_uuid(text(r, key))) return false;
	}
	for (const char* key : {"projectKey", "organizationRole", "memberJoinedAt", "subjectHash"}) {
		if (text(r, key).empty()) return false;
	}
	for (const char* key : {"authenticationRevision", "authTime", "expiresAt"}) {
		if (!core::jwt::is_js_safe_integer(r.at(key))) return false;
	}
	const auto& amr = r.at("amr");
	return amr.is_array() && std::all_of(amr.begin(), amr.end(), [](const Json& method) { return method.is_string(); });
}

std::string issue(io::Redis& redis, const Json& record) {
	const std::int64_t ttl = integer(record.at("expiresAt")) - core::now_ms() / 1000;
	if (ttl <= 0) throw AppError(401, "Enterprise session expired");
	const std::string token = "ces_" + lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32));
	redis.set_ex(session_key(token), lapilli::json::stringify(record), ttl);
	return token;
}

Json read(io::Redis& redis, const std::string& token) {
	const auto raw = redis.get(session_key(token));
	if (!raw) throw AppError(401, "Enterprise session expired or revoked");
	auto record = lapilli::json::try_parse(*raw);
	if (!record || !valid_record(*record) || integer(record->at("expiresAt")) * 1000 <= core::now_ms()) {
		throw AppError(401, "Enterprise session expired or invalid");
	}
	return std::move(*record);
}

/** publicEnterpriseSession。 */
Json view(const Json& record) {
	Json out = Json::object();
	for (const char* key : {"userId", "projectKey", "organizationId", "organizationRole", "authTime", "amr", "expiresAt"}) out[key] = record.at(key);
	return out;
}

// ── 対応付け ────────────────────────────────────────────────

struct Identity {
	std::string user_id, revision;
	bool active = false;
};

std::optional<Identity> find_identity(io::Database& db, const std::string& project_key, const std::string& digest) {
	const auto rows = db.query("SELECT user_id, revision, is_active FROM enterprise_identities WHERE project_key = $1 AND subject_hash = $2", {project_key, digest});
	if (rows.empty()) return std::nullopt;
	return Identity{*rows.rows[0][0], *rows.rows[0][1], rows.rows[0][2] == "t"};
}

Identity require_identity(io::Database& db, const std::string& project_key, const std::string& digest) {
	auto identity = find_identity(db, project_key, digest);
	if (!identity || !identity->active) throw AppError(403, "Cloudflare identity has not been assigned to an active organization member");
	return std::move(*identity);
}

/** recordIdentitySuggestion: 組織の一員なら「この subject はこの人」と残す。管理者が確定するまでログインはできない。 */
void suggest_identity(io::Database& db, const Connection& connection, const std::string& digest, const std::string& user_id) {
	db.query("INSERT INTO enterprise_identity_suggestions (project_key, subject_hash, user_id) "
	         "SELECT $1, $2, user_id FROM organization_members WHERE organization_id = $3 AND user_id = $4 "
	         "ON CONFLICT (project_key, subject_hash) DO UPDATE SET user_id = EXCLUDED.user_id, last_seen_at = now()",
	         {connection.project_key, digest, connection.organization_id, user_id});
}

// ── セッション ──────────────────────────────────────────────

/** 発行した時点の事実が、今も 1 つも変わっていないこと。 */
Json verify_session(ProjectCommandContext& ctx, const std::string& token) {
	Json session = read(ctx.redis, token);
	if (session.at("projectKey") != ctx.project_key) throw AppError(403, "Enterprise session belongs to another application");
	const auto connection = require_connection(ctx.db, ctx.project_key);
	const auto identity = require_identity(ctx.db, ctx.project_key, text(session, "subjectHash"));
	const auto member = require_membership(ctx.db, connection, text(session, "userId"));
	if (session.at("organizationId") != connection.organization_id || session.at("connectionRevision") != connection.revision ||
	    session.at("userId") != identity.user_id || session.at("identityRevision") != identity.revision || session.at("organizationRole") != member.role ||
	    session.at("memberJoinedAt") != member.joined_at || integer(session.at("authenticationRevision")) != member.mfa_revision ||
	    integer(session.at("expiresAt")) * 1000 <= core::now_ms()) {
		throw AppError(401, "Enterprise session expired or authorization changed");
	}
	return session;
}

/** 出した token がすぐ使えることを確かめてから渡す。だめなら残さない。 */
std::string issue_verified(ProjectCommandContext& ctx, const Json& record) {
	const auto token = issue(ctx.redis, record);
	try {
		verify_session(ctx, token);
	} catch (const std::exception&) {
		ctx.redis.del({session_key(token)});
		throw;
	}
	return token;
}

Json login(ProjectCommandContext& ctx, const Json& p) {
	SessionStore(ctx.redis, ctx.db, ctx.config).check_rate_limit("enterprise-login:" + ctx.project_key, 60, 60);
	const auto connection = require_connection(ctx.db, ctx.project_key);
	if (ctx.external == nullptr) throw AppError(503, "Enterprise login is not available");
	const auto authentication = verify_cloudflare(*ctx.external, connection, text(p, "assertion"), core::now_ms());
	const auto digest = subject_hash(authentication.subject);
	// 管理者が止めた対応付けのある subject は、提案し直さない。
	if (!find_identity(ctx.db, ctx.project_key, digest)) suggest_identity(ctx.db, connection, digest, authentication.user_id);
	const auto identity = require_identity(ctx.db, ctx.project_key, digest);
	const auto member = require_membership(ctx.db, connection, identity.user_id);
	const auto joined = core::parse_iso8601(member.joined_at);
	if (authentication.user_id != identity.user_id || authentication.revision != member.mfa_revision || !joined ||
	    authentication.auth_time < *joined / 1000) {
		throw AppError(401, "Cloudflare authentication predates the current membership or credentials");
	}
	Json record = Json::object();
	record["userId"] = identity.user_id;
	record["projectKey"] = ctx.project_key;
	record["organizationId"] = connection.organization_id;
	record["connectionRevision"] = connection.revision;
	record["identityRevision"] = identity.revision;
	record["subjectHash"] = digest;
	record["organizationRole"] = member.role;
	record["memberJoinedAt"] = member.joined_at;
	record["authenticationRevision"] = member.mfa_revision;
	record["authTime"] = authentication.auth_time;
	record["amr"] = authentication.amr;
	record["expiresAt"] = std::min({authentication.expires_at, authentication.auth_time + connection.max_authentication_age,
	                                core::now_ms() / 1000 + connection.max_session_seconds});
	const auto token = issue_verified(ctx, record);
	return Json{{"enterpriseToken", token}, {"session", view(record)}};
}

/** 期限は延びない。新しい token を確かめたあとで古いほうを使い切るので、途中で失敗しても手元の token は残る。 */
Json refresh(ProjectCommandContext& ctx, const std::string& token) {
	const Json session = verify_session(ctx, token);
	const auto replacement = issue_verified(ctx, session);
	if (!ctx.redis.getdel(session_key(token))) {
		ctx.redis.del({session_key(replacement)});
		throw AppError(401, "Enterprise session already used or revoked");
	}
	return Json{{"enterpriseToken", replacement}, {"session", view(session)}};
}

Json execute(ProjectCommandContext& ctx, const std::string& action, const Json& p) {
	const auto token = text(p, "enterpriseToken");
	if (action == "login") return login(ctx, p);
	if (action == "verify") return view(verify_session(ctx, token));
	if (action == "refresh") return refresh(ctx, token);
	if (action == "logout") {
		verify_session(ctx, token);
		ctx.redis.del({session_key(token)});
		return Json{{"revoked", true}};
	}
	const Json* user = cmd::field(p, "userId");
	if (user == nullptr || !user->is_string()) throw AppError(400, "userId is required");
	return Json{{"revoked", revoke_user(ctx.db, ctx.project_key, user->get<std::string>())}};
}

} // namespace

std::string subject_hash(const std::string& subject) { return lapilli::crypto::sha256_hex(subject); }

bool revoke_user(io::Database& db, const std::string& project_key, const std::string& user_id) {
	if (!is_uuid(user_id)) throw AppError(400, "Invalid user ID");
	return !db.query("UPDATE enterprise_identities SET is_active = false, revision = gen_random_uuid() WHERE project_key = $1 AND user_id = $2 RETURNING user_id",
	                 {project_key, user_id}).empty();
}

Authentication verify_cloudflare(External& external, const Connection& connection, const std::string& assertion, std::int64_t now_ms) {
	if (assertion.size() > core::jwt::max_token_bytes) throw AppError(401, "Invalid Cloudflare assertion");
	const auto require = [](bool ok) {
		if (!ok) throw AppError(401, "Cloudflare assertion, authentication method, or authentication time could not be verified");
	};
	const auto kid = core::rs256::key_id(assertion);
	require(kid && lapilli::text::js_length(*kid) <= 256);
	// 期限の切れた鍵では通さない (鍵を取れない間は断る)。
	const auto key = external.edge_keys.get(external.fetch, connection.team_domain, *kid, now_ms, false);
	require(key.has_value());
	Json claims;
	try {
		claims = core::rs256::verify(assertion, *key, now_ms / 1000, 0);
	} catch (const core::jwt::JwtError&) {
		require(false);
	}
	const std::int64_t now = now_ms / 1000;
	const auto count = [&require](const Json& object, const char* name) {
		const Json* value = cmd::field(object, name);
		require(value != nullptr && core::jwt::is_js_safe_integer(*value) && lapilli::json::js_number_value(*value) >= 0);
		return integer(*value);
	};
	require(text(claims, "iss") == "https://" + connection.team_domain && core::rs256::has_audience(claims, connection.audience));
	require(text(claims, "type") == "app" && (!claims.contains("common_name") || claims.at("common_name") == ""));
	Authentication a;
	a.subject = text(claims, "sub");
	a.issued_at = count(claims, "iat");
	a.expires_at = count(claims, "exp");
	require(is_input_uuid(a.subject) && a.expires_at > now && a.expires_at > a.issued_at && a.issued_at <= now + clock_skew);
	// 認証の事実は、署名の中に Access が中継した Cernere の claim だけを見る。欠けていれば新しさを示せない。
	const Json* relayed = cmd::field(claims, "custom");
	const Json custom = relayed != nullptr && relayed->is_object() ? *relayed : Json::object();
	const Json* amr = cmd::field(custom, "amr");
	require(amr != nullptr && amr->is_array() && !amr->empty() && amr->size() <= 16);
	for (const auto& method : *amr) {
		require(method.is_string() && !method.get_ref<const std::string&>().empty() && lapilli::text::js_length(method.get_ref<const std::string&>()) <= 64);
		a.amr.push_back(method.get<std::string>());
	}
	a.auth_time = count(custom, "auth_time");
	a.revision = count(custom, "cr_auth_revision");
	a.user_id = text(custom, "cr_user_id");
	require(is_input_uuid(a.user_id) && text(custom, "cr_connection_revision") == connection.revision);
	require(a.auth_time <= a.issued_at + clock_skew && a.auth_time <= now + clock_skew && now - a.auth_time <= connection.max_authentication_age);
	require(!connection.require_mfa || std::find(a.amr.begin(), a.amr.end(), "mfa") != a.amr.end());
	return a;
}

void register_project_commands(ProjectDispatcher& d) {
	for (const std::string action : {"login", "verify", "refresh", "logout", "revoke_user"}) {
		d.add("enterprise", action, [action](ProjectCommandContext& ctx, const Json& p) {
			const Json record{{"projectKey", ctx.project_key}, {"action", action}};
			const auto rejected = [&record] {
				Json failed = record;
				failed["error"] = "enterprise authorization rejected";
				log_auth_event("enterprise.session.failed", failed);
			};
			try {
				Json result = execute(ctx, action, p);
				log_auth_event("enterprise.session", record);
				return result;
			} catch (const AppError&) {
				rejected();
				throw;
			} catch (const std::exception& e) {
				// 障害は資格の誤りと分ける。呼ぶ側は、手元のセッションを捨てずにやり直せる。
				if (is_storage_failure(e)) {
					Json failed = record;
					failed["error"] = "enterprise session storage is unavailable";
					log_auth_event("enterprise.session.failed", failed);
					throw AppError(503, "Enterprise session is temporarily unavailable", "enterprise_unavailable");
				}
				rejected();
				throw AppError(401, "Enterprise authorization could not be verified");
			}
		});
	}
}

} // namespace cr::app::enterprise

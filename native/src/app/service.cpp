#include "app/identity.hpp"
#include <map>
// http/composite-exchange.ts, auth/composite-session.ts, http/composite-service-handler.ts
#include "app/auth_code.hpp"
#include "app/command_util.hpp"
#include "app/consent.hpp"
#include "app/consent_flow.hpp"
#include "app/federation.hpp"
#include "app/input_uuid.hpp"
#include "app/passkey.hpp"
#include "app/project_dispatch.hpp"
#include "app/service.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"
#include <algorithm>

namespace cr::app::service {
namespace {
const Json &field(const Json &p, const char *k) {
	static const Json nil = nullptr;
	auto i = p.find(k);
	return i == p.end() ? nil : *i;
}
std::string str(const Json &p, const char *k) {
	const auto &v = field(p, k);
	return v.is_string() ? v.get<std::string>() : "";
}
HttpReply reply(Json data, int status = 200) { return {status, std::move(data), {}, {}}; }
[[noreturn]] void invalid() { throw AppError(401, "Service session is not valid"); }
ProjectClaims credential(AuthDeps &d, const std::string &header, bool exchange = false) {
	auto token = core::jwt::extract_bearer(header);
	auto c = verify_project_token_claims(d.config, token.value_or(""), core::now_ms() / 1000);
	if (!c || !is_current_project_credential(d.db, c->client_id, c->project_key, c->credential_generation)) {
		if (exchange)
			throw AppError(401, "Invalid or expired auth code");
		invalid();
	}
	return *c;
}
void supported(const Json &definition) {
	if (definition.contains("onsite_mfa") && field(definition.at("onsite_mfa"), "required") != false)
		throw AppError(501, "onsite MFA is not available in this server build");
}
struct Access {
	Json revision = nullptr;
	PermissionKeys granted, allowed;
};
Access access(io::Database &db, const std::string &project, const std::string &user, bool exchange = false) {
	Access result;
	const auto rows =
	    db.query("SELECT granted,revoked_at," + cmd::iso("decided_at") +
	                 " FROM user_service_consents WHERE user_id=$1 AND subject_kind='project' AND subject_key=$2",
	             {user, project});
	if (!rows.empty()) {
		const auto &r = rows.rows.front();
		if (r[1]) {
			if (exchange)
				throw AppError(401, "Invalid or expired auth code");
			invalid();
		}
		result.revision = cmd::nullable(r[2]);
		auto grants = cmd::parse_jsonb(r[0]);
		if (!grants.is_array())
			invalid();
		for (auto &v : grants)
			if (v.is_string())
				result.granted.insert(v.get<std::string>());
	}
	auto permissions = get_user_permissions(db, project, user);
	for (auto &v : permissions.at("permissions"))
		if (v.at("allowed") == true)
			result.allowed.insert(str(v, "key"));
	if (!result.allowed.contains("identity.basic"))
		invalid();
	return result;
}
Json view(const ServiceIdentity &id, const Access &a) {
	return Json{{"id", id.subject},
	            {"displayName", id.display_name},
	            {"role", id.role},
	            {"email", a.allowed.contains("identity_claim.email") ? cmd::nullable(id.email) : Json(nullptr)}};
}
Json actor(const Json &source, const ServiceIdentity &identity) {
	Json result = {{"userId", source.at("sub")},
	               {"displayName", identity.display_name},
	               {"email", cmd::nullable(identity.email)},
	               {"role", identity.role},
	               {"authEpoch", source.at("authEpoch")}};
	for (auto k : {"authentication", "deviceId"})
		if (!field(source, k).is_null())
			result[k] = source.at(k);
	return result;
}
struct Context {
	std::string project, grant, user;
	Json definition;
	ServiceIdentity identity;
	Access permissions;
	std::int64_t expires;
};
Context current(AuthDeps &d, const std::string &header, const Json &input, bool bound) {
	auto project = credential(d, header);
	auto rows = d.db.query("SELECT schema_definition FROM managed_projects WHERE client_id=$1 AND key=$2 AND is_active "
	                       "AND credential_generation=$3",
	                       {project.client_id, project.project_key, std::to_string(project.credential_generation)});
	if (rows.empty() || !d.config.paseto)
		invalid();
	auto def = cmd::parse_jsonb(rows.rows.front()[0]);
	supported(def);
	auto audience = registered_hub_url(def, project.project_key, d.config.is_development);
	Json claims;
	try {
		claims =
		    core::paseto::verify_project_token(*d.config.paseto, str(input, "projectToken"), audience, core::now_ms());
	} catch (const core::paseto::PasetoError &) {
		invalid();
	}
	auto &ref = field(claims, "compositeGrant");
	auto id = str(ref, "id");
	if (str(claims, "projectKey") != project.project_key || field(ref, "version") != 1 || !is_uuid(id))
		invalid();
	auto &redis = d.sessions.redis();
	auto record = lapilli::json::try_parse(redis.get("composite-grant:" + id).value_or(""));
	if (!record)
		invalid();
	auto &g = *record;
	auto &source = field(g, "source");
	auto user = str(source, "sub");
	if (field(g, "version") != 1 || str(g, "projectKey") != project.project_key || str(g, "audience") != audience ||
	    !is_uuid(user) || !core::jwt::is_js_safe_integer(field(source, "authEpoch")) || str(source, "role").empty() ||
	    str(g, "subjectId") != str(claims, "sub") || str(g, "role") != str(claims, "role") ||
	    !g.contains("consentRevision") || !core::jwt::is_js_safe_integer(field(g, "issuedAt")))
		invalid();
	auto issued = g.at("issuedAt").get<std::int64_t>();
	auto expires =
	    std::min(core::parse_iso8601(str(claims, "exp")).value_or(0), issued + composite_grant_ttl_seconds * 1000);
	if (issued > core::now_ms() || expires <= core::now_ms())
		invalid();
	if (bound && redis.get("composite-session:" + id) != "active:" + str(input, "sessionBinding"))
		throw AppError(401, "Service session is not active");
	assert_user_session_current(d.db, d.config, source);
	require_service_access(d.db, user);
	auto identity = load_service_identity(d.db, user);
	if (!identity || identity->subject != str(g, "subjectId") || identity->role != str(g, "role"))
		invalid();
	auto permissions = access(d.db, project.project_key, identity->subject);
	if (permissions.revision != g.at("consentRevision") || expires <= core::now_ms())
		invalid();
	return {project.project_key, id, user, def, *identity, permissions, expires};
}
bool sized(const std::string &s, std::size_t min, std::size_t max) {
	auto n = lapilli::text::to_utf16(s).size();
	return n >= min && n <= max;
}
bool digest(const std::string &s) {
	return s.size() == 43 &&
	       s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == s.npos;
}
void validate(const Json &p, bool operation) {
	if (!p.is_object() || !sized(str(p, "projectToken"), 1, 16384) || !digest(str(p, "sessionBinding")) ||
	    (!operation && p.size() != 2) ||
	    (operation &&
	     (p.size() != (p.contains("permit") ? 7U : 6U) || !sized(str(p, "action"), 2, 128) ||
	      !sized(str(p, "resource"), 1, 512) || !digest(str(p, "contentDigest")) ||
	      !is_input_uuid(str(p, "requestId")) || (p.contains("permit") && !sized(str(p, "permit"), 32, 512)))))
		throw AppError(400, "Invalid service authority request");
}
std::string risk(const Context &ctx, const std::string &action, bool explicit_consent = false) {
	auto policy = require_service_operation_policy(ctx.definition, action);
	auto risk = str(policy, "risk");
	for (auto &v : policy.at("permissions"))
		if (!ctx.permissions.allowed.contains(v.get<std::string>()))
			throw AppError(403, "Service operation permission is not granted");
	if (explicit_consent || risk != "read")
		for (auto &v : policy.at("permissions"))
			if (!ctx.permissions.granted.contains(v.get<std::string>()))
				throw AppError(403, "Explicit consent is required for this service operation");
	return risk;
}
int remaining(const Context &c) {
	auto seconds = (c.expires - core::now_ms() + 999) / 1000;
	if (seconds < 1)
		throw AppError(401, "Service session expired");
	return static_cast<int>(std::min<std::int64_t>(900, seconds));
}
HttpReply operation(io::Redis &redis, const Context &c, const Json &p, bool authorize) {
	auto action = str(p, "action"), binding = str(p, "sessionBinding"), request = str(p, "requestId"),
	     level = risk(c, action);
	// The order is part of the JSON.stringify digest, including the original requestId.
	Json target = {{"version", 1},
	               {"project", c.project},
	               {"grant", c.grant},
	               {"user", c.identity.subject},
	               {"session", binding},
	               {"action", action},
	               {"risk", level},
	               {"resource", p.at("resource")},
	               {"contentDigest", p.at("contentDigest")},
	               {"requestId", request}};
	auto hash = lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(lapilli::json::stringify(target)));
	ActionTarget expected{c.user, "service:" + c.project + ":" + binding, "service.operation", hash};
	Json fields = {{"projectKey", c.project},
	               {"userId", c.identity.subject},
	               {"action", action},
	               {"requestId", request},
	               {"resourceDigest", hash}};
	if (authorize) {
		if (!redis.set_ex_nx("composite-operation:" + c.grant + ":" + request, hash, remaining(c)))
			throw AppError(409, "Service operation request was already attempted", "operation_already_attempted");
		auto proof = issue_action_proof(redis, expected, 30);
		log_auth_event("service.operation.authorized", fields);
		return reply(Json{{"permit", proof.at("proof")}, {"expiresIn", 30}, {"risk", level}});
	}
	consume_action_proof(redis, str(p, "permit"), expected);
	log_auth_event("service.operation.consumed", fields);
	return reply(Json{{"allowed", true}, {"requestId", request}, {"risk", level}});
}
HttpReply scoped_identity(AuthDeps &d, const std::string &route, const Json &p, const std::string &header) {
	struct Contract {
		const char *action, *resource, *risk;
	};
	static const std::map<std::string, Contract> contracts{
	    {"identity-organizations", {"identity.organizations.read", "self:organizations", "sensitive_read"}},
	    {"identity-face-consent-status", {"identity.face-consent.read", "self:face-consent", "sensitive_read"}},
	    {"identity-face-consent-create", {"identity.face-consent.create", "self:face-consent", "important"}},
	    {"identity-face-consent-revoke", {"identity.face-consent.revoke", "self:face-consent", "important"}}};
	auto it = contracts.find(route);
	if (it == contracts.end())
		throw AppError(404, "Unknown scoped identity operation");
	const auto &contract = it->second;
	auto raw = str(p, "payload");
	if (!p.is_object() || p.size() != 5 || !sized(str(p, "projectToken"), 1, 16384) ||
	    !digest(str(p, "sessionBinding")) || !is_input_uuid(str(p, "requestId")) || !digest(str(p, "permit")) ||
	    !field(p, "payload").is_string() || !sized(raw, 0, 4096))
		throw AppError(400, "Invalid scoped identity request");
	auto payload = lapilli::json::try_parse(raw);
	if (!payload)
		throw AppError(400, "Invalid identity payload");
	identity::validate_payload(route, *payload);
	auto c = current(d, header, p, true);
	if (risk(c, contract.action, true) != contract.risk)
		throw AppError(403, "Scoped identity risk is not correctly configured");
	Json target = p;
	target.erase("payload");
	target["action"] = contract.action;
	target["resource"] = contract.resource;
	target["contentDigest"] = lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(raw));
	authority(d, "consume", target.dump(), header);
	// Only the native account from the verified grant may own the operation.
	return reply(Json{{"requestId", p.at("requestId")},
	                  {"risk", contract.risk},
	                  {"data", identity::scoped(d.db, route, c.user, *payload)}});
}
} // namespace
HttpReply session_code(AuthDeps &d, const Json &p, const std::string &header) {
	auto token = core::jwt::extract_bearer(header);
	if (!token)
		throw AppError(401, "no_session");
	Json claims;
	try {
		claims = verify_user_token(d.db, d.config, *token, core::now_ms() / 1000);
	} catch (const Revoked &) {
		throw AppError(401, "invalid_session");
	}
	auto user = str(claims, "sub");
	d.sessions.check_rate_limit("session-code:" + user, 10, 60);
	auto target = str(p, "target"), client = str(p, "client_id");
	if (target.empty())
		throw AppError(400, "target is required");
	if (!is_pkce_s256_challenge(field(p, "code_challenge")))
		throw AppError(400, "S256 code_challenge is required");
	if (client.empty())
		throw AppError(400, "client_id and target are required");
	auto project = project_composite_target(d.db, d.config, client, target);
	registered_hub_url(project.schema_definition, project.key, d.config.is_development);
	supported(project.schema_definition);
	if (p.contains("code_audience") && p.at("code_audience") != "service")
		throw AppError(400, "Invalid authorization code audience");
	auto origin = lapilli::url::parse(target)->origin();
	Json binding = {{"audience", "service"},
	                {"projectKey", project.key},
	                {"origin", origin},
	                {"codeChallenge", p.at("code_challenge")}};
	require_service_access(d.db, user);
	auto identity = load_service_identity(d.db, user);
	if (!identity)
		throw AppError(401, "user_not_found");
	auto state = current_user_state(d.db, user);
	Json source = {{"sub", user},
	               {"role", state.role},
	               {"mfaRevision", state.mfa_revision},
	               {"authEpoch", claims.value("authEpoch", std::int64_t{0})}};
	for (auto k : {"authentication", "deviceId"})
		if (!field(claims, k).is_null())
			source[k] = claims.at(k);
	Json cont = str(p, "targetMode") == "redirect"
	                ? Json{{"kind", "redirect"}, {"url", target}}
	                : Json{{"kind", "post_message"}, {"origin", origin}, {"state", str(p, "state")}};
	if (auto denied = service_consent_gate(d, actor(source, *identity), binding, "browser", cont))
		return reply(*denied, 403);
	assert_user_session_current(d.db, d.config, claims);
	return reply(Json{{"authCode", issue_auth_code(d.sessions.redis(), binding, source)}});
}
HttpReply exchange(AuthDeps &d, const Json &p, const std::string &header) {
	auto c = credential(d, header, true);
	auto record =
	    consume_auth_code(d.sessions.redis(), str(p, "code"), {"service", c.project_key, "", str(p, "code_verifier")});
	if (!record)
		throw AppError(401, "Invalid or expired auth code");
	auto &binding = record->at("binding"), &source = record->at("subject");
	auto project = project_composite_target(d.db, d.config, c.client_id, str(binding, "origin"));
	if (project.key != c.project_key)
		throw AppError(401, "Invalid or expired auth code");
	auto audience = registered_hub_url(project.schema_definition, project.key, d.config.is_development);
	supported(project.schema_definition);
	assert_user_session_current(d.db, d.config, source);
	auto user = str(source, "sub");
	require_service_access(d.db, user);
	auto identity = load_service_identity(d.db, user);
	if (!identity)
		throw AppError(401, "Invalid or expired auth code");
	if (service_consent_gate(d, actor(source, *identity), binding, "service", nullptr, false))
		throw AppError(403, "Consent to this service's permissions is required", "consent_required");
	auto a = access(d.db, project.key, identity->subject, true);
	if (!d.config.paseto)
		throw AppError(503, "project-token signing unavailable: PASETO keys not configured");
	auto id = create_composite_grant(d.sessions.redis(), Json{{"projectKey", project.key},
	                                                          {"audience", audience},
	                                                          {"subjectId", identity->subject},
	                                                          {"role", identity->role},
	                                                          {"source", source},
	                                                          {"consentRevision", a.revision}});
	core::paseto::ProjectTokenParams params{
	    id,       identity->subject,          project.key, identity->role, identity->display_name,
	    audience, composite_grant_ttl_seconds};
	auto token =
	    core::paseto::sign(*d.config.paseto, core::paseto::project_claims(params, core::now_ms(), random_uuid()));
	return reply(Json{{"user", view(*identity, a)}, {"projectToken", token}});
}
HttpReply authority(AuthDeps &d, const std::string &action, const std::string &body, const std::string &header) {
	bool op = action == "authorize" || action == "consume";
	bool known = op || action == "bind" || action == "check" || action == "revoke";
	try {
		auto p = lapilli::json::try_parse(body);
		if (!p)
			throw AppError(400, "Invalid JSON");
		if (action.starts_with("identity-"))
			return scoped_identity(d, action, *p, header);
		if (!known) {
			if (action == "delegate" || action == "consume-delegation" || action == "delegate-upload" ||
			    action == "begin-upload" || action == "finalize-upload" || action == "cancel-upload")
				throw AppError(501, "Service action is not available in this server build");
			throw AppError(404, "Unknown service authority action");
		}
		validate(*p, op);
		auto c = current(d, header, *p, action != "bind");
		d.sessions.check_rate_limit("service-authority:" + c.project + ":" + c.identity.subject, 300, 60);
		auto key = "composite-session:" + c.grant, binding = str(*p, "sessionBinding"), active = "active:" + binding;
		auto &redis = d.sessions.redis();
		if (action == "bind") {
			if (!redis.set_ex_nx(key, active, remaining(c)) && redis.get(key) != active)
				throw AppError(401, "Service session is already bound or revoked");
		}
		if (action == "revoke") {
			if (redis
			        .eval("if redis.call('GET',KEYS[1])==ARGV[1] then "
			              "redis.call('SET',KEYS[1],ARGV[2],'KEEPTTL');return 1 end;return 0",
			              {key}, {active, "revoked:" + binding})
			        .integer != 1)
				throw AppError(401, "Service session is not active");
			return reply(Json{{"revoked", true}});
		}
		if (op)
			return operation(redis, c, *p, action == "authorize");
		return reply(Json{{"user", view(c.identity, c.permissions)},
		                  {"projectKey", c.project},
		                  {"expiresAt", core::to_iso8601(c.expires)}});
	} catch (const AppError &e) {
		log_auth_event("service.operation.rejected",
		               Json{{"phase", known ? action : "unknown"}, {"reason", e.code().empty() ? "denied" : e.code()}});
		throw;
	}
}
} // namespace cr::app::service

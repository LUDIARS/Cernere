// Domain: authentication
// @implements SPEC-COMPOSITE-OPERATION-GUARD
// @implements SPEC-COMPOSITE-DELEGATION
#include "app/mfa.hpp"
#include "app/onsite.hpp"
#include "core/client_ip.hpp"
#include "core/integer.hpp"
#include "app/identity.hpp"
#include <cctype>
#include <map>
#include <set>
// http/composite-exchange.ts, auth/composite-session.ts,
// http/composite-service-handler.ts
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
// This field is server-only. Consent carries the binding verbatim. A legacy grant or
// ordinary session code cannot stand in for a verified onsite login.
Json onsite_stamp(const Json &requirement, std::int64_t generation, const std::string &audience, const Json &source) {
	return Json{{"requirement", requirement}, {"generation", generation}, {"audience", audience},
	            {"userId", source.at("sub")}, {"revision", source.at("mfaRevision")}, {"epoch", source.at("authEpoch")}};
}
void check_onsite(const Json &def, const ProjectClaims &project, const std::string &audience, const Json &source,
                  const Json &record) {
	auto required = onsite_requirement(def);
	if (!required) {
		if (record.contains("onsiteVerification")) invalid();
		return;
	}
	if (project.project_key != "glab" || !source.contains("mfaRevision") ||
	    field(record, "onsiteVerification") != onsite_stamp(*required, project.credential_generation, audience, source))
		invalid();
}
struct Access {
	Json revision = nullptr;
	PermissionKeys granted, allowed;
};
Access access(io::Database &db, const std::string &project, const std::string &user, bool exchange = false) {
	Access result;
	const auto rows = db.query("SELECT granted,revoked_at," + cmd::iso("decided_at") +
	                               " FROM user_service_consents WHERE user_id=$1 AND "
	                               "subject_kind='project' AND subject_key=$2",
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
Json view(const ServiceIdentity &id) {
	return Json{{"id", id.subject},
	            {"displayName", id.display_name},
	            {"role", id.role},
	            {"email", nullptr}};
}
Json actor(const Json &source, const ServiceIdentity &identity) {
	Json result = {{"userId", source.at("sub")},
	               {"displayName", identity.display_name},
	               {"email", nullptr},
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
	std::string audience;
	std::int64_t generation;
	std::int64_t issued = 0;
	Json record = nullptr;
};
// The shape of a grant and its binding to the project. Nothing here changes with time.
void check_record(const ProjectClaims &project, const Json &def, const std::string &audience, const Json &g,
                  const Json *claims) {
	auto &source = field(g, "source");
	auto user = str(source, "sub");
	if (field(g, "version") != 1 || str(g, "projectKey") != project.project_key || str(g, "audience") != audience ||
	    !is_uuid(user) || !core::jwt::is_js_safe_integer(field(source, "authEpoch")) || str(source, "role").empty() ||
	    (claims && (str(g, "subjectId") != str(*claims, "sub") || str(g, "role") != str(*claims, "role"))) ||
	    !g.contains("consentRevision") || !core::jwt::is_js_safe_integer(field(g, "issuedAt")))
		invalid();
	check_onsite(def, project, audience, source, g);
}
struct Standing {
	ServiceIdentity identity;
	Access permissions;
};
// Whether the user behind a grant still stands: account, device, federation and consent to the project.
Standing standing(AuthDeps &d, const ProjectClaims &project, const Json &g) {
	auto &source = g.at("source");
	auto user = str(source, "sub");
	assert_user_session_current(d.db, d.config, source, project.project_key);
	require_service_access(d.db, user);
	auto identity = load_service_identity(d.db, user);
	if (!identity || identity->subject != str(g, "subjectId") || identity->role != str(g, "role"))
		invalid();
	auto permissions = access(d.db, project.project_key, identity->subject);
	if (permissions.revision != g.at("consentRevision"))
		invalid();
	return {*identity, permissions};
}
std::string grant_key(const std::string &id) { return "composite-grant:" + id; }
std::string session_key(const std::string &id) { return "composite-session:" + id; }
std::string active_mark(const std::string &binding) { return "active:" + binding; }
Context checked_session(AuthDeps &d, const ProjectClaims &project, const Json &def, const std::string &audience,
                        const std::string &id, const std::string &binding, bool bound, std::int64_t limit,
                        const Json *claims) {
	auto &redis = d.sessions.redis();
	auto record = lapilli::json::try_parse(redis.get(grant_key(id)).value_or(""));
	if (!record)
		invalid();
	auto &g = *record;
	check_record(project, def, audience, g, claims);
	auto issued = g.at("issuedAt").get<std::int64_t>();
	auto expires = std::min(limit, issued + composite_grant_ttl_seconds * 1000);
	if (issued > core::now_ms() || expires <= core::now_ms())
		invalid();
	if (bound && redis.get(session_key(id)) != active_mark(binding))
		throw AppError(401, "Service session is not active");
	auto [identity, permissions] = standing(d, project, g);
	if (expires <= core::now_ms())
		invalid();
	return {project.project_key,          id, str(g.at("source"), "sub"), def, identity, permissions, expires, audience,
	        project.credential_generation, issued, g};
}
struct Registered {
	ProjectClaims project;
	Json definition;
	std::string audience;
};
Registered delegation_source(AuthDeps &d, const std::string &key, std::int64_t generation) {
	auto rows = d.db.query("SELECT client_id,schema_definition FROM managed_projects "
	                       "WHERE is_active AND key=$1 AND credential_generation=$2",
	                       {key, std::to_string(generation)});
	if (rows.empty())
		throw AppError(403, "Delegation source changed");
	auto &r = rows.rows.front();
	auto def = cmd::parse_jsonb(r[1]);
	auto audience = registered_hub_url(def, key, d.config.is_development);
	return {{r[0].value_or(""), key, generation}, std::move(def), std::move(audience)};
}
Context stored_session(AuthDeps &d, const Json &source) {
	auto [project, def, audience] =
	    delegation_source(d, str(source, "projectKey"), source.at("credentialGeneration").get<std::int64_t>());
	return checked_session(d, project, def, audience, str(source, "grantId"),
	                       str(source, "sessionBinding"), true, source.at("expiresAt").get<std::int64_t>(), nullptr);
}
Context current(AuthDeps &d, const ProjectClaims &project, const Json &input, bool bound) {
	auto rows = d.db.query("SELECT schema_definition FROM managed_projects WHERE "
	                       "client_id=$1 AND key=$2 AND is_active "
	                       "AND credential_generation=$3",
	                       {project.client_id, project.project_key, std::to_string(project.credential_generation)});
	if (rows.empty() || !d.config.paseto)
		invalid();
	auto def = cmd::parse_jsonb(rows.rows.front()[0]);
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
	return checked_session(d, project, def, audience, id, str(input, "sessionBinding"), bound,
	                       core::parse_iso8601(str(claims, "exp")).value_or(0), &claims);
}
bool sized(const std::string &s, std::size_t min, std::size_t max) {
	auto n = lapilli::text::to_utf16(s).size();
	return n >= min && n <= max;
}
bool digest(const std::string &s) {
	return s.size() == 43 && s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVW"
	                                             "XYZ0123456789_-") == s.npos;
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
	// The order is part of the JSON.stringify digest, including the original
	// requestId.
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
// Delegation binds both credential generations and both current consent
// decisions. Preserve Zod's field order when hashing the record for the shared
// proof store.
std::string hash_text(const std::string &s) {
	return lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(s));
}
Json envelope(const Json &p, bool issue, bool operation_only = false) {
	auto bad = AppError(400, issue ? "Invalid delegation request" : "Invalid delegated operation");
	auto path = str(p, "path"), action = str(p, "action");
	static const std::set<std::string> methods{"GET", "HEAD", "POST", "PUT", "PATCH", "DELETE"};
	if (!p.is_object() ||
	    p.size() != (operation_only ? 7u
	                 : issue        ? 11u
	                                : 8u) ||
	    !sized(action, 2, 128) || !std::isalpha(static_cast<unsigned char>(action.front())) ||
	    action.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTU"
	                             "VWXYZ0123456789_.:-") != action.npos ||
	    !methods.contains(str(p, "method")) || !sized(path, 1, 4096) || !path.starts_with('/') ||
	    path.starts_with("//") || str(p, "resource") != path || !digest(str(p, "contentDigest")) ||
	    !digest(str(p, "headersDigest")) || !is_input_uuid(str(p, "requestId")))
		throw bad;
	auto url = lapilli::url::parse("https://delegation.invalid")->resolve(path);
	if (!url || url->origin() != "https://delegation.invalid" || url->pathname + url->search != path ||
	    path.find('#') != path.npos)
		throw bad;
	if (issue) {
		if (!sized(str(p, "projectToken"), 1, 16384) || !digest(str(p, "sessionBinding")) ||
		    !sized(str(p, "targetProject"), 1, 128) || !lapilli::url::parse(str(p, "targetAudience")))
			throw bad;
	} else if (!operation_only && !digest(str(p, "delegationToken")))
		throw bad;
	Json op = Json::object();
	for (auto k : {"action", "method", "path", "resource", "contentDigest", "headersDigest", "requestId"})
		op[k] = p.at(k);
	return op;
}
struct Target {
	Json definition;
	std::int64_t generation;
	Access permissions;
};
Target delegation_target(AuthDeps &d, const Context &src, const std::string &key) {
	auto rows = d.db.query("SELECT schema_definition,credential_generation FROM "
	                       "managed_projects WHERE key=$1 AND is_active",
	                       {key});
	if (rows.empty() || key == src.project)
		throw AppError(403, "Invalid delegation destination");
	auto &r = rows.rows.front();
	auto def = cmd::parse_jsonb(r[0]);
	supported(def);
	Access permissions;
	try {
		permissions = access(d.db, key, src.identity.subject);
	} catch (const AppError &e) {
		if (e.status() != 401)
			throw;
		throw AppError(403, "Destination access is not granted");
	}
	if (permissions.revision.is_null())
		throw AppError(403, "Destination consent is required");
	return {std::move(def), core::require_integer<std::int64_t>(*r[1]), std::move(permissions)};
}
std::string delegated_risk(const Context &src, const Target &dst, const std::string &key, const std::string &action) {
	auto level = risk({key, {}, src.user, dst.definition, src.identity, dst.permissions, src.expires, {}, 0}, action, true);
	if (risk(src, "delegate." + key + "." + action, true) != level)
		throw AppError(403, "Delegation risk classification differs between services");
	return level;
}
struct Destination {
	std::string project, audience, level;
	std::int64_t generation;
	Access permissions;
	Json upload;
};
Destination destination(AuthDeps &d, const Context &src, const std::string &key, const std::string &action) {
	auto [def, generation, permissions] = delegation_target(d, src, key);
	auto level = delegated_risk(src, {def, generation, permissions}, key, action);
	return {key,         registered_hub_url(def, key, d.config.is_development),         level, generation,
	        permissions, field(require_service_operation_policy(def, action), "upload")};
}
Json delegation_record(const Context &src, const Destination &dst, const Json &op, const std::string &binding,
                       std::int64_t now, std::int64_t expires) {
	return Json{{"version", 1},
	            {"source", Json{{"projectKey", src.project},
	                            {"audience", src.audience},
	                            {"credentialGeneration", src.generation},
	                            {"grantId", src.grant},
	                            {"sessionBinding", binding},
	                            {"userId", src.user},
	                            {"subjectId", src.identity.subject},
	                            {"expiresAt", src.expires}}},
	            {"target", Json{{"projectKey", dst.project},
	                            {"audience", dst.audience},
	                            {"credentialGeneration", dst.generation},
	                            {"consentRevision", dst.permissions.revision}}},
	            {"operation", op},
	            {"risk", dst.level},
	            {"issuedAt", now},
	            {"expiresAt", expires}};
}
ActionTarget expectation(const Json &record) {
	auto &src = record.at("source");
	return {str(src, "userId"),
	        "delegation:" + str(src, "projectKey") + ":" + str(src, "sessionBinding") + ":" +
	            str(record.at("target"), "projectKey"),
	        "service.operation", hash_text(lapilli::json::stringify(record))};
}
std::pair<Context, Destination> revalidate(AuthDeps &d, const ProjectClaims &target, const Json &record, const Json &op,
                                           bool fresh) {
	auto bad = AppError(403, "Delegation is missing, expired or invalid");
	if (!record.is_object())
		throw bad;
	auto &source = field(record, "source"), &dest = field(record, "target");
	for (auto v : {&field(record, "issuedAt"), &field(record, "expiresAt"), &field(source, "expiresAt"),
	               &field(source, "credentialGeneration")})
		if (!core::jwt::is_js_safe_integer(*v))
			throw bad;
	auto issued = record.at("issuedAt").get<std::int64_t>(), expires = record.at("expiresAt").get<std::int64_t>();
	auto grant = str(source, "grantId"), binding = str(source, "sessionBinding");
	if (issued <= 0 || issued > core::now_ms() || (fresh && expires <= core::now_ms()) || expires > issued + 30000 ||
	    !is_uuid(grant) || !digest(binding))
		throw bad;
	if (str(dest, "projectKey") != target.project_key ||
	    field(dest, "credentialGeneration") != target.credential_generation || field(record, "operation") != op)
		throw AppError(403, "Delegation does not match this destination or operation");
	auto src = stored_session(d, source);
	auto dst = destination(d, src, target.project_key, str(op, "action"));
	if (dst.generation != target.credential_generation || expires > src.expires ||
	    (fresh && expires <= core::now_ms()) || delegation_record(src, dst, op, binding, issued, expires) != record)
		throw AppError(403, "Destination authorization changed");
	return {src, dst};
}
// Only bounded authorization metadata reaches Cernere. The destination captures and hashes the bytes.
constexpr std::int64_t max_upload = 2147483648LL;
std::int64_t positive(const Json &p, const char *name, std::int64_t max = 9007199254740991LL) {
	auto &v = field(p, name);
	if (!core::jwt::is_js_safe_integer(v) || v < 1 || v > max)
		return 0;
	return v.get<std::int64_t>();
}
struct Limits {
	std::int64_t bytes, seconds;
	explicit Limits(const Json &p)
	    : bytes(positive(p, "maximumBytes", max_upload)), seconds(positive(p, "timeoutSeconds", 300)) {
		if (!p.is_object() || p.size() != 2)
			bytes = 0;
	}
	bool valid() const { return bytes > 0 && seconds > 0; }
	Json json() const { return Json{{"maximumBytes", bytes}, {"timeoutSeconds", seconds}}; }
	void narrow(const Limits &other) {
		bytes = std::min(bytes, other.bytes);
		seconds = std::min(seconds, other.seconds);
	}
};
ActionTarget upload_target(const Json &arrival) {
	auto &record = arrival.at("delegation"), &src = record.at("source");
	return {str(src, "userId"),
	        "upload:" + str(src, "projectKey") + ":" + str(src, "sessionBinding") + ":" +
	            str(record.at("target"), "projectKey"),
	        "service.operation", hash_text(lapilli::json::stringify(arrival))};
}
AppError upload_denied() { return AppError(403, "Upload authority is missing, expired or invalid"); }
void save_upload(io::Redis &redis, const std::string &key, const Json &value, std::int64_t deadline) {
	auto ttl = (deadline - core::now_ms() + 999) / 1000;
	if (ttl < 1 || !redis.set_ex_nx(key, lapilli::json::stringify(value), ttl))
		throw upload_denied();
}
HttpReply issue_upload(io::Redis &redis, const Json &record, const Limits &limits, std::int64_t bytes) {
	Json arrival = {{"version", 1}, {"delegation", record}, {"byteLength", bytes}, {"limits", limits.json()}};
	auto token = str(issue_action_proof(redis, upload_target(arrival), 30), "proof");
	auto expires = positive(record, "expiresAt");
	save_upload(redis, "composite-upload-arrival:" + hash_text(token), arrival, expires);
	auto &op = record.at("operation"), &src = record.at("source");
	log_auth_event("service.operation.authorized", Json{{"phase", "delegate-upload"},
	                                                    {"projectKey", src.at("projectKey")},
	                                                    {"userId", src.at("subjectId")},
	                                                    {"action", op.at("action")},
	                                                    {"requestId", op.at("requestId")}});
	return reply(
	    Json{{"arrivalToken", token}, {"requestId", op.at("requestId")}, {"expiresAt", core::to_iso8601(expires)}});
}
HttpReply upload(AuthDeps &d, const std::string &route, const Json &p, const std::string &header) {
	auto target = credential(d, header);
	d.sessions.check_rate_limit("service-upload-target:" + target.project_key, 1000, 60);
	bool begin = route == "begin-upload", cancel = route == "cancel-upload";
	auto token = str(p, begin ? "arrivalToken" : "receipt"), binding = str(p, "requestBinding");
	auto bad = AppError(400, cancel  ? "Invalid upload cancellation"
	                         : begin ? "Invalid upload reservation"
	                                 : "Invalid upload completion");
	if (!p.is_object() || !digest(token) || !digest(binding) || p.size() != (cancel ? 2U : begin ? 10U : 11U))
		throw bad;
	Json op;
	if (!cancel) {
		if (str(p, "risk") != "important" ||
		    (begin ? !Limits(field(p, "limits")).valid() : !positive(p, "byteLength", max_upload)))
			throw bad;
		Json fields = p;
		for (auto k : {"arrivalToken", "receipt", "requestBinding", "limits", "risk", "byteLength"})
			fields.erase(k);
		if (begin)
			fields["contentDigest"] = std::string(43, 'A');
		try {
			op = envelope(fields, false, true);
		} catch (const AppError &) {
			throw bad;
		}
	}
	auto &redis = d.sessions.redis();
	// A syntactically valid finalize or cancel consumes the receipt even on a later mismatch.
	auto raw = begin ? redis.get("composite-upload-arrival:" + hash_text(token))
	                 : redis.getdel("composite-upload-reservation:" + hash_text(token));
	auto value = lapilli::json::try_parse(raw.value_or(""));
	if (!value)
		throw upload_denied();
	auto &arrival = begin ? *value : field(*value, "arrival");
	auto &record = field(arrival, "delegation"), &dest = field(record, "target");
	auto bytes = positive(arrival, "byteLength", max_upload), issued = positive(record, "issuedAt"),
	     expires = positive(record, "expiresAt"), source_expiry = positive(field(record, "source"), "expiresAt");
	Limits limits(field(arrival, "limits"));
	auto now = core::now_ms(), begun = begin ? now : positive(*value, "begunAt"),
	     deadline = positive(*value, "deadline");
	if (field(arrival, "version") != 1 || arrival.size() != 4 || !limits.valid() || !bytes || bytes > limits.bytes ||
	    str(record, "risk") != "important" || !issued || begun < issued || begun > now || begun >= expires ||
	    expires > issued + 30000 || expires > source_expiry || now >= source_expiry ||
	    str(dest, "projectKey") != target.project_key ||
	    field(dest, "credentialGeneration") != target.credential_generation)
		throw upload_denied();
	if (!begin) {
		Limits fixed(field(*value, "limits"));
		if (value->size() != 6 || field(*value, "version") != 1 || str(*value, "requestBinding") != binding ||
		    !fixed.valid() || fixed.bytes > limits.bytes || fixed.seconds > limits.seconds || bytes > fixed.bytes ||
		    deadline <= now || deadline > source_expiry || deadline > begun + fixed.seconds * 1000)
			throw upload_denied();
		if (cancel) {
			auto rows = d.db.query("SELECT schema_definition FROM managed_projects WHERE key=$1 AND "
			                       "credential_generation=$2 AND is_active",
			                       {target.project_key, std::to_string(target.credential_generation)});
			if (rows.empty() || registered_hub_url(cmd::parse_jsonb(rows.rows.front()[0]), target.project_key,
			                                       d.config.is_development) != str(dest, "audience"))
				throw upload_denied();
			return reply(Json{{"cancelled", true}});
		}
		if (positive(p, "byteLength") != bytes || op != field(record, "operation"))
			throw AppError(403, "Completed upload differs from the reserved operation");
	} else {
		op["contentDigest"] = str(field(record, "operation"), "contentDigest");
		if (!digest(str(op, "contentDigest")) || op != field(record, "operation"))
			throw AppError(403, "Upload request differs from the authorized operation");
	}
	auto [src, dst] = revalidate(d, target, record, op, begin);
	Limits policy(dst.upload);
	if (!policy.valid() || bytes > policy.bytes)
		throw AppError(403, "Upload policy changed");
	if (begin) {
		limits.narrow(policy);
		limits.narrow(Limits(p.at("limits")));
		begun = core::now_ms();
		deadline = std::min(source_expiry, begun + limits.seconds * 1000);
		if (bytes > limits.bytes || begun >= expires || deadline <= begun)
			throw upload_denied();
		Json reservation = {{"version", 1},     {"arrival", arrival},   {"requestBinding", binding},
		                    {"begunAt", begun}, {"deadline", deadline}, {"limits", limits.json()}};
		consume_action_proof(redis, token, upload_target(arrival));
		auto receipt = lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32));
		save_upload(redis, "composite-upload-reservation:" + hash_text(receipt), reservation, deadline);
		return reply(Json{{"receipt", receipt},
		                  {"requestId", op.at("requestId")},
		                  {"risk", "important"},
		                  {"byteLength", bytes},
		                  {"contentDigest", op.at("contentDigest")},
		                  {"limits", limits.json()},
		                  {"expiresAt", core::to_iso8601(deadline)}});
	}
	if (core::now_ms() >= std::min(deadline, begun + policy.seconds * 1000))
		throw AppError(403, "Upload policy changed");
	log_auth_event("service.operation.consumed", Json{{"phase", "upload"},
	                                                  {"projectKey", dst.project},
	                                                  {"userId", src.identity.subject},
	                                                  {"action", op.at("action")},
	                                                  {"requestId", op.at("requestId")}});
	return reply(Json{{"allowed", true},
	                  {"requestId", op.at("requestId")},
	                  {"projectKey", dst.project},
	                  {"sourceProject", src.project},
	                  {"risk", dst.level},
	                  {"expiresAt", core::to_iso8601(deadline)},
	                  {"user", view(src.identity)}});
}
HttpReply delegate(AuthDeps &d, const Json &p, const std::string &header, bool issue, bool transfer = false) {
	Json op;
	if (transfer) {
		if (!positive(p, "byteLength", max_upload))
			throw AppError(400, "Invalid upload delegation");
		auto q = p;
		q.erase("byteLength");
		try {
			op = envelope(q, true);
		} catch (const AppError &) {
			throw AppError(400, "Invalid upload delegation");
		}
	} else
		op = envelope(p, issue);
	auto request = str(op, "requestId"), action = str(op, "action");
	auto &redis = d.sessions.redis();
	if (issue) {
		auto src = current(d, credential(d, header), p, true);
		d.sessions.check_rate_limit("service-delegation:" + src.project + ":" + src.identity.subject, 300, 60);
		auto dst = destination(d, src, str(p, "targetProject"), action);
		Limits limits(dst.upload);
		if (transfer && (dst.level != "important" || !limits.valid() || positive(p, "byteLength") > limits.bytes ||
		                 dst.audience != str(p, "targetAudience")))
			throw AppError(403, "Upload is outside the destination policy");
		if (dst.audience != str(p, "targetAudience"))
			throw AppError(403, "Delegation audience differs from the registered destination");
		auto now = core::now_ms(), expires = std::min(src.expires, now + 30000);
		auto record = delegation_record(src, dst, op, str(p, "sessionBinding"), now, expires);
		if (!redis.set_ex_nx("composite-delegation-request:" + src.grant + ":" + request, "attempted", remaining(src)))
			throw AppError(409, "Delegation request was already attempted", "operation_already_attempted");
		if (transfer)
			return issue_upload(redis, record, limits, positive(p, "byteLength"));
		auto token = str(issue_action_proof(redis, expectation(record), 30), "proof");
		redis.set_ex("composite-delegation:" + hash_text(token), lapilli::json::stringify(record), 30);
		log_auth_event("service.operation.authorized", Json{{"phase", "delegate"},
		                                                    {"projectKey", src.project},
		                                                    {"userId", src.identity.subject},
		                                                    {"action", action},
		                                                    {"requestId", request}});
		return reply(
		    Json{{"delegationToken", token}, {"requestId", request}, {"expiresAt", core::to_iso8601(expires)}});
	}
	auto target = credential(d, header);
	d.sessions.check_rate_limit("service-delegation-consume:" + target.project_key, 1000, 60);
	auto token = str(p, "delegationToken");
	auto record = lapilli::json::try_parse(redis.get("composite-delegation:" + hash_text(token)).value_or(""));
	if (!record)
		throw AppError(403, "Delegation is missing, expired or invalid");
	auto [src, dst] = revalidate(d, target, *record, op, true);
	auto expires = positive(*record, "expiresAt");
	consume_action_proof(redis, token, expectation(*record));
	log_auth_event("service.operation.consumed", Json{{"phase", "delegation"},
	                                                  {"projectKey", target.project_key},
	                                                  {"userId", src.identity.subject},
	                                                  {"action", action},
	                                                  {"requestId", request}});
	return reply(Json{{"allowed", true},
	                  {"requestId", request},
	                  {"projectKey", dst.project},
	                  {"sourceProject", src.project},
	                  {"risk", dst.level},
	                  {"expiresAt", core::to_iso8601(expires)},
	                  {"user", view(src.identity)}});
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
	auto c = current(d, credential(d, header), p, true);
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
HttpReply composite_onsite(AuthDeps &d, const std::string &action, const std::string &body,
                           const std::string &header, const AuthRequestCtx &ctx) {
	if (body.size() > 4096) throw AppError(413, "Request body too large");
	limit_mfa(d.sessions.redis(), "onsite-http:" + core::rate_limit_subject(ctx.ip), 120, 60);
	auto token = core::jwt::extract_bearer(header);
	if (!token) throw AppError(401, "Cernere session required");
	auto claims = verify_user_token(d.db, d.config, *token, core::now_ms()/1000);
	if (!is_cernere_frontend_origin(d.config, ctx.origin) || lapilli::url::parse(ctx.origin)->origin() != ctx.origin)
		throw AppError(403, "Invalid Composite origin");
	auto parsed = lapilli::json::try_parse(body);
	auto bad = AppError(400, "Invalid onsite login request");
	if (!parsed || !parsed->is_object()) throw bad;
	const auto &p = *parsed;
	auto client = str(p, "client_id"), target = str(p, "target"), mode = str(p, "targetMode"), state = str(p, "state");
	auto challenge = str(p, "code_challenge"), ticket = str(p, "mfaToken");
	if (p.size() != (p.contains("mfaToken") ? 6u : 5u) || client.empty() || client.size()>512 ||
	    target.size()>2048 || !lapilli::url::parse(target) || (mode!="redirect" && mode!="post_message") ||
	    state.size()<32 || state.size()>512 || state.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=std::string::npos ||
	    !is_pkce_s256_challenge(field(p,"code_challenge")) ||
	    (p.contains("mfaToken") && (!p.at("mfaToken").is_string() || ticket.size()>128))) throw bad;
	auto project = project_composite_target(d.db, d.config, client, target);
	if (project.key != "glab") {
		if (action=="available") return reply(Json{{"available", false}});
		throw AppError(403, "Onsite login is unavailable for this service");
	}
	auto requirement = onsite_requirement(project.schema_definition);
	if (action=="available") return reply(Json{{"available", requirement.has_value()}});
	if (!requirement) throw AppError(403, "Onsite login is not enabled for this service");
	auto audience = registered_hub_url(project.schema_definition, project.key, d.config.is_development);
	auto user = str(claims,"sub");
	require_service_access(d.db,user);
	auto before = current_user_state(d.db,user);
	auto digest = lapilli::crypto::sha256_hex(lapilli::json::stringify(
	    Json::array({"composite-onsite",*token,client,target,mode,state,challenge})));
	if (action!="begin" && action!="finish") throw bad;
	if (auto next = onsite_step(d,action=="begin",ticket,digest,user,*requirement,*token)) return reply(*next);
	auto live = d.db.query("SELECT credential_generation FROM managed_projects WHERE key='glab' AND is_active "
	                       "AND client_id=$1 AND schema_definition=$2::jsonb", {client,project.schema_definition.dump()});
	if (live.empty()) throw AppError(403,"Onsite login no longer matches the current service policy");
	auto origin = lapilli::url::parse(target)->origin();
	Json source{{"sub",user},{"role",before.role},{"mfaRevision",before.mfa_revision},{"authEpoch",before.auth_epoch}};
	for (auto name : {"deviceId","authentication"})
		if (!field(claims,name).is_null()) source[name]=claims.at(name);
	assert_user_session_current(d.db,d.config,source);
	auto identity = load_service_identity(d.db,user);
	if (!identity) throw AppError(401,"Cernere session expired");
	Json binding{{"audience","service"},{"projectKey",project.key},{"origin",origin},{"codeChallenge",challenge},
	             {"onsiteVerification",onsite_stamp(*requirement,core::require_integer<std::int64_t>(*live.rows.front()[0]),audience,source)}};
	Json cont = mode=="redirect" ? Json{{"kind","redirect"},{"url",target},{"state",state}}
	                             : Json{{"kind","post_message"},{"origin",origin},{"state",state}};
	if (auto denied = service_consent_gate(d,actor(source,*identity),binding,"browser",cont)) return reply(*denied);
	return reply(Json{{"authCode",issue_auth_code(d.sessions.redis(),binding,source)}});
}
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
	                ? Json{{"kind", "redirect"}, {"url", target}, {"state", str(p, "state")}}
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
	check_onsite(project.schema_definition, c, audience, source, binding);
	assert_user_session_current(d.db, d.config, source, c.project_key);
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
	Json grant{{"projectKey", project.key},
	                                                          {"audience", audience},
	                                                          {"subjectId", identity->subject},
	                                                          {"role", identity->role},
	                                                          {"source", source},
	                                                          {"consentRevision", a.revision}};
	if (binding.contains("onsiteVerification")) grant["onsiteVerification"] = binding.at("onsiteVerification");
	auto id = create_composite_grant(d.sessions.redis(), std::move(grant));
	core::paseto::ProjectTokenParams params{
	    id,       identity->subject,          project.key, identity->role, identity->display_name,
	    audience, composite_grant_ttl_seconds};
	auto token =
	    core::paseto::sign(*d.config.paseto, core::paseto::project_claims(params, core::now_ms(), random_uuid()));
	return reply(Json{{"user", view(*identity)}, {"projectToken", token}});
}
HttpReply authority(AuthDeps &d, const std::string &action, const std::string &body, const std::string &header) {
	bool op = action == "authorize" || action == "consume";
	bool known = op || action == "bind" || action == "check" || action == "revoke";
	try {
		auto p = lapilli::json::try_parse(body);
		if (!p)
			throw AppError(400, "Invalid JSON");
		if (action == "delegate" || action == "consume-delegation")
			return delegate(d, *p, header, action == "delegate");
		if (action.starts_with("identity-"))
			return scoped_identity(d, action, *p, header);
		if (!known) {
			if (action == "delegate-upload")
				return delegate(d, *p, header, true, true);
			if (action == "begin-upload" || action == "finalize-upload" || action == "cancel-upload")
				return upload(d, action, *p, header);
			throw AppError(404, "Unknown service authority action");
		}
		validate(*p, op);
		auto c = current(d, credential(d, header), *p, action != "bind");
		d.sessions.check_rate_limit("service-authority:" + c.project + ":" + c.identity.subject, 300, 60);
		auto key = session_key(c.grant), binding = str(*p, "sessionBinding"), active = active_mark(binding);
		auto &redis = d.sessions.redis();
		if (action == "bind") {
			if (!redis.set_ex_nx(key, active, remaining(c)) && redis.get(key) != active)
				throw AppError(401, "Service session is already bound or revoked");
		}
		if (action == "revoke") {
			if (redis
			        .eval("if redis.call('GET',KEYS[1])==ARGV[1] then "
			              "redis.call('SET',KEYS[1],ARGV[2],'KEEPTTL');return 1 "
			              "end;return 0",
			              {key}, {active, "revoked:" + binding})
			        .integer != 1)
				throw AppError(401, "Service session is not active");
			return reply(Json{{"revoked", true}});
		}
		if (op)
			return operation(redis, c, *p, action == "authorize");
		return reply(Json{{"user", view(c.identity)},
		                  {"projectKey", c.project},
		                  {"expiresAt", core::to_iso8601(c.expires)}});
	} catch (const AppError &e) {
		log_auth_event("service.operation.rejected",
		               Json{{"phase", known ? action : "unknown"}, {"reason", e.code().empty() ? "denied" : e.code()}});
		throw;
	}
}
// ---- Proofs that let one service call another for a user ----
SessionLogin session_login(AuthDeps &d, const ProjectClaims &caller, const Json &proof) {
	validate(proof, false);
	auto c = [&] {
		try {
			return current(d, caller, proof, true);
		} catch (const UnregisteredHub &) {
			invalid();
		}
	}();
	d.sessions.check_rate_limit("service-authority:" + c.project + ":" + c.identity.subject, 300, 60);
	return {caller, c.grant, str(proof, "sessionBinding"), c.audience, c.user, c.identity.subject, c.issued, c.expires, c.record};
}
std::string session_delegation(AuthDeps &d, const SessionLogin &login, const std::string &target,
                               const std::set<std::string> &actions) {
	auto [project, def, audience] = [&] {
		try {
			return delegation_source(d, login.caller.project_key, login.caller.credential_generation);
		} catch (const UnregisteredHub &) {
			invalid();
		}
	}();
	if (audience != login.audience)
		invalid();
	check_record(project, def, audience, login.record, nullptr);
	auto [identity, permissions] = standing(d, project, login.record);
	Context src{project.project_key, login.grant, login.user, def, identity, permissions, login.expires, audience,
	            project.credential_generation};
	auto dst = delegation_target(d, src, target);
	auto &accepted = field(dst.definition, "session_operations");
	for (auto &action : actions) {
		if (!accepted.is_array() || std::ranges::find(accepted, Json(action)) == accepted.end())
			throw AppError(403, "The operation does not accept a session proof");
		delegated_risk(src, dst, target, action);
	}
	return lapilli::json::stringify(dst.permissions.revision);
}
std::vector<bool> signed_out(io::Redis &redis, const std::vector<const SessionLogin *> &logins) {
	std::vector<bool> out(logins.size(), false);
	if (logins.empty())
		return out;
	std::vector<std::string> command{"MGET"};
	for (auto *login : logins)
		command.push_back(session_key(login->grant));
	auto asked = core::now_ms();
	auto marks = redis.command(command).elements;
	if (marks.size() != logins.size())
		throw std::runtime_error("unexpected answer from the session store");
	// The mark disappears with the login's own expiry, which is not a sign-out. Before that, a missing mark is.
	constexpr std::int64_t rounding = 2000;
	for (std::size_t i = 0; i < logins.size(); ++i) {
		bool found = marks[i].type == io::RedisReply::Type::bulk;
		out[i] = found ? marks[i].str != active_mark(logins[i]->binding) : asked < logins[i]->expires - rounding;
	}
	return out;
}
std::map<std::string, std::string> standing_marks(io::Database &db, const std::vector<std::string> &users) {
	// Everything `standing` and `delegation_target` read about a user, folded into one value in one round trip.
	auto rows = db.query(
	    "SELECT u.id::text, md5(jsonb_build_array(u.role, u.access_status, u.auth_epoch, u.mfa_revision, m::text, f::text, "
	    "p.role, p.access_status, EXISTS (SELECT 1 FROM account_federations o WHERE o.subject_id = u.id), "
	    "(SELECT string_agg(jsonb_build_array(d.id, d.root_passkey_id, d.client_kind, d.token_key_id, d.auth_epoch, "
	    "d.authentication::text, d.proof_project, d.proof_public_key IS NULL, d.proof_ip_tag IS NULL, d.expires_at > now())::text, ';' ORDER BY d.id) "
	    "FROM device_credentials d WHERE d.user_id = u.id AND d.revoked_at IS NULL), "
	    "(SELECT string_agg(k.id::text, ';' ORDER BY k.id) FROM passkeys k WHERE k.user_id = u.id AND k.revoked_at IS NULL), "
	    "(SELECT string_agg(c::text, ';' ORDER BY c.subject_key) FROM user_service_consents c "
	    "WHERE c.user_id = coalesce(f.subject_id, u.id) AND c.subject_kind = 'project'), "
	    "(SELECT string_agg(jsonb_build_array(x.service_id, x.category_key)::text, ';' ORDER BY x.service_id, x.category_key) "
	    "FROM user_data_optouts x WHERE x.user_id = coalesce(f.subject_id, u.id)))::text) "
	    "FROM users u LEFT JOIN account_federation_members m ON m.user_id = u.id "
	    "LEFT JOIN account_federations f ON f.id = m.federation_id LEFT JOIN users p ON p.id = f.primary_user_id "
	    "WHERE u.id IN (SELECT jsonb_array_elements_text($1::jsonb)::uuid)",
	    {Json(users).dump()});
	std::map<std::string, std::string> out;
	for (auto &row : rows.rows)
		out.emplace(row[0].value_or(""), row[1].value_or(""));
	return out;
}
} // namespace cr::app::service

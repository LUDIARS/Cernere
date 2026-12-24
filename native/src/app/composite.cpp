// auth/auth-session.ts, auth/identity-verification.ts and ws/composite-auth.ts
#include "app/composite.hpp"
#include "app/auth_code.hpp"
#include "app/command_util.hpp"
#include "app/consent_flow.hpp"
#include "app/federation.hpp"
#include "app/project_dispatch.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"
#include <algorithm>
namespace cr::app::composite {
namespace {
constexpr int ttl = 600;
const Json &get(const Json &v, std::string_view key) {
	static const Json nil = nullptr;
	auto i = v.find(std::string(key));
	return i == v.end() ? nil : *i;
}
std::string str(const Json &v, std::string_view key) {
	const auto &x = get(v, key);
	return x.is_string() ? x.get<std::string>() : "";
}
std::string session_key(const std::string &ticket) { return "auth_session:" + ticket; }
Json claims(const Json &actor) {
	Json result = {{"sub", actor.at("userId")},
	               {"role", actor.at("role")},
	               {"mfaRevision", actor.at("mfaRevision")},
	               {"authEpoch", actor.at("authEpoch")}};
	if (actor.contains("authentication"))
		result["authentication"] = actor.at("authentication");
	return result;
}
struct Session {
	std::string key, raw;
	Json data;
};
std::optional<Session> load(AuthDeps &d, const std::string &ticket) {
	if (!is_uuid(ticket))
		return std::nullopt;
	auto key = session_key(ticket);
	auto raw = d.sessions.redis().get(key);
	if (!raw)
		return std::nullopt;
	auto data = lapilli::json::try_parse(*raw);
	if (!data || str(*data, "ticket") != ticket)
		return std::nullopt;
	if (str(*data, "state") != "pending_device") // 途中の challenge_pending は Node 版のメールの確認番号待ち
		return std::nullopt;
	auto &actor = get(*data, "user");
	auto &binding = get(*data, "authCodeBinding");
	auto &auth = get(actor, "authentication");
	if (!is_uuid(str(actor, "userId")) || str(actor, "role").empty() ||
	    !core::jwt::is_js_safe_integer(get(actor, "authEpoch")) ||
	    !core::jwt::is_js_safe_integer(get(actor, "mfaRevision")) || !core::jwt::is_authentication_evidence(auth) ||
	    std::find(auth.at("amr").begin(), auth.at("amr").end(), "mfa") == auth.at("amr").end() ||
	    actor.contains("deviceId") || !binding.is_object())
		return std::nullopt;
	auto audience = str(binding, "audience");
	if (audience == "cernere") {
		auto own = lapilli::url::parse(d.config.frontend_url);
		if (!own || get(binding, "origin") != own->origin() || data->contains("projectKey"))
			return std::nullopt;
	} else if (audience == "service" || audience == "kiosk") {
		auto project = str(binding, "projectKey");
		if (project.empty() || (data->contains("projectKey") && get(*data, "projectKey") != project))
			return std::nullopt;
		auto rows = d.db.query("SELECT schema_definition FROM managed_projects WHERE key=$1 AND is_active", {project});
		if (rows.empty())
			return std::nullopt;
		auto def = cmd::parse_jsonb(rows.rows[0][0]);
		if (def.contains("onsite_mfa") && get(def.at("onsite_mfa"), "required") != false)
			return std::nullopt;
		if (!is_composite_origin(get(def, "hub_url"), project, d.config.is_development))
			return std::nullopt;
		if (audience == "kiosk") {
			auto scopes = declared_service_scopes(def);
			if (std::find(scopes.begin(), scopes.end(), "auth-code:kiosk-exchange") == scopes.end())
				return std::nullopt;
		} else {
			auto origins = declared_composite_origins(def, project, d.config.is_development);
			if (std::find(origins.begin(), origins.end(), str(binding, "origin")) == origins.end())
				return std::nullopt;
		}
	} else
		return std::nullopt;
	if (audience != "kiosk" && !is_pkce_s256_challenge(get(binding, "codeChallenge")))
		return std::nullopt;
	try {
		assert_user_session_current(d.db, d.config, claims(actor));
	} catch (const Revoked &) {
		return std::nullopt;
	}
	return Session{key, *raw, *data};
}
Reply error(const std::string &reason, bool retry = true, int close = 0) {
	return {{Json{{"type", "error"}, {"retryable", retry}, {"reason", reason}}}, close, reason};
}
Reply expired() { return error("session expired", false, 4401); }
Reply state(const std::string &name, Json data = nullptr) {
	Json out = {{"type", "state"}, {"state", name}};
	if (!data.is_null())
		out["data"] = data;
	return {{out}, 0, {}};
}
} // namespace
bool valid_ticket(AuthDeps &d, const std::string &ticket) { return load(d, ticket).has_value(); }
// Do not ignore extra MFA fields or let a caller supply an existing binding, subject or scope.
Json public_action(MfaDeps &d, const Json &input, const std::optional<std::string> &project,
                   const AuthRequestCtx &ctx) {
	if (!input.is_object())
		throw AppError(400, "Invalid MFA request");
	Json mfa = Json::object(), destination = Json::object();
	for (auto &[k, v] : input.items()) {
		if (k == "mfaToken" || k == "method" || k == "code")
			mfa[k] = v;
		else if ((k == "code_challenge" || k == "target" || k == "client_id" || k == "code_audience") &&
		         v.is_string())
			destination[k] = v;
		else
			throw AppError(400, "Invalid MFA request");
	}
	auto deny = []() { throw AppError(401, "Invalid Composite destination"); };
	auto frontend = lapilli::url::parse(d.config.frontend_url);
	if (!project && (!frontend || frontend->origin() != ctx.origin))
		deny();
	parse_mfa_input(mfa);
	auto method = require_mfa_method(mfa);
	if (method == "onsite")
		throw AppError(501, "onsite MFA is not available in this server build");
	if (str(mfa, "mfaToken").empty() || str(mfa, "code").empty())
		throw AppError(400, "Invalid MFA request");
	auto &challenge = get(destination, "code_challenge");
	if (!is_pkce_s256_challenge(challenge))
		throw AppError(400, "S256 code_challenge is required");
	Json binding = {{"codeChallenge", challenge}};
	if (!project) {
		// An unscoped REST challenge is for the Cernere frontend alone.
		if (destination.size() != 1)
			deny();
		binding["audience"] = "cernere";
		binding["origin"] = ctx.origin;
	} else {
		auto client = str(destination, "client_id"), target = str(destination, "target");
		if (client.empty() || target.empty())
			throw AppError(400, "client_id and target are required");
		if (destination.contains("code_audience") && destination.at("code_audience") != "service")
			throw AppError(400, "Invalid authorization code audience");
		auto url = lapilli::url::parse(target);
		if (!url || !url->username.empty() || !url->password.empty())
			deny();
		auto dest = project_composite_target(d.db, d.config, client, target);
		if (dest.key != *project)
			deny();
		registered_hub_url(dest.schema_definition, *project, d.config.is_development);
		if (dest.schema_definition.contains("onsite_mfa") &&
		    get(dest.schema_definition.at("onsite_mfa"), "required") != false)
			throw AppError(501, "onsite MFA is not available in this server build");
		binding["audience"] = "service";
		binding["projectKey"] = *project;
		binding["origin"] = url->origin();
	}
	return verify(d, mfa, binding, project, ctx);
}
Json verify(MfaDeps &mfa, const Json &input, const Json &binding, const std::optional<std::string> &project,
            const AuthRequestCtx &ctx) {
	auto p = parse_mfa_input(input);
	auto method = require_mfa_method(p);
	if (method == "onsite")
		throw AppError(501, "onsite MFA is not available in this server build");
	auto actor = verify_mfa_challenge(mfa, str(p, "mfaToken"), method, str(p, "code"), "composite", std::nullopt,
	                                  project, [&](const MfaUser &user, io::Database &tx, const Json &auth) {
		                                  auto current = current_user_state(tx, user.id);
		                                  Json a = {{"userId", user.id},
		                                            {"displayName", cmd::nullable(user.display_name)},
		                                            {"email", cmd::nullable(user.email)},
		                                            {"role", current.role},
		                                            {"authentication", auth},
		                                            {"authEpoch", user.auth_epoch},
		                                            {"mfaRevision", user.mfa_revision}};
		                                  assert_user_session_current(tx, mfa.config, claims(a));
		                                  return a;
	                                  });
	auto ticket = random_uuid();
	Json record = {{"ticket", ticket}, {"state", "pending_device"}, {"user", actor}};
	if (ctx.ip)
		record["ip"] = *ctx.ip;
	if (!ctx.user_agent.empty())
		record["userAgent"] = ctx.user_agent;
	if (project)
		record["projectKey"] = *project;
	record["authCodeBinding"] = binding;
	record["createdAt"] = core::now_ms();
	if (!mfa.redis.set_ex_nx(session_key(ticket), record.dump(), ttl))
		throw AppError(503, "MFA is temporarily unavailable");
	std::string path = "/auth/composite-ws?ticket=" + ticket;
	Json result = {{"deviceVerificationRequired", true}, {"ticket", ticket}, {"wsPath", path}};
	auto base = lapilli::url::parse(mfa.config.frontend_url);
	if (base && (base->protocol == "http:" || base->protocol == "https:"))
		result["wsUrl"] = "ws" + base->origin().substr(4) + path;
	return result;
}
Json normalize(const Json &fp) {
	Json value = Json::object();
	for (auto key : {"os", "platform", "arch", "screen", "timezone", "language"})
		value["machine"][key] = get(get(fp, "machine"), key);
	for (auto key : {"vendor", "browser", "version"})
		value["browser"][key] = get(get(fp, "browser"), key);
	return value;
}
std::string device_hash(const Json &norm) {
	// Node's JSON.stringify replacer restricts nested keys too. Use the hash only for lookup.
	Json projection = {{"browser", Json{{"browser", norm.at("browser").at("browser")}}}, {"machine", Json::object()}};
	return lapilli::crypto::sha256_hex(projection.dump());
}
namespace {
// Only one of several concurrent sockets may complete the login.
bool consume(io::Redis &r, const Session &s) {
	return r.eval("if redis.call('GET',KEYS[1])==ARGV[1] then return redis.call('DEL',KEYS[1]) end return 0", {s.key}, {s.raw})
	           .integer == 1;
}
Reply finish(AuthDeps &d, const Json &session) {
	auto &actor = session.at("user"), &binding = session.at("authCodeBinding");
	auto user = str(actor, "userId"), key = str(session, "projectKey");
	auto subject = claims(actor);
	assert_user_session_current(d.db, d.config, subject);
	d.db.query("UPDATE users SET last_login_at=now(),updated_at=now() WHERE id=$1", {user});
	if (binding.at("audience") != "cernere") {
		auto owner = require_service_access(d.db, user).subject;
		if (binding.at("audience") == "service") {
			if (auto blocked = service_consent_gate(d, actor, binding, key.empty() ? "browser" : "service", nullptr))
				return {{Json{{"type", "consent_required"}, {"consentUrl", blocked->at("consentUrl")}}},
				        1000,
				        "consent required"};
		}
		if (!key.empty())
			ensure_user_project_row(d.db, key, owner);
	}
	assert_user_session_current(d.db, d.config, subject);
	auto code = issue_auth_code(d.sessions.redis(), binding, subject);
	return {{Json{{"type", "state"}, {"state", "authenticated"}}, Json{{"type", "authenticated"}, {"authCode", code}}},
	        1000,
	        "done"};
}
Reply device(AuthDeps &d, const Session &s, const Json &fp) {
	if (!get(fp, "machine").is_object() && !get(fp, "browser").is_object())
		return error("fingerprint is empty — please retry");
	auto norm = normalize(fp);
	auto hash = device_hash(norm);
	auto &actor = s.data.at("user");
	auto user = str(actor, "userId"), ip = str(s.data, "ip");
	auto &redis = d.sessions.redis();
	auto known = d.db.query(
	    "UPDATE trusted_devices SET last_seen_at=now(),last_ip=coalesce($5,last_ip) WHERE user_id=$1 AND "
	    "device_hash=$2 AND machine_info=$3::jsonb AND browser_info=$4::jsonb AND revoked_at IS NULL RETURNING id",
	    {user, hash, norm.at("machine").dump(), norm.at("browser").dump(),
	     ip.empty() ? io::PgValue() : io::PgValue(ip)});
	if (!known.empty()) {
		if (!consume(redis, s))
			return expired();
		return finish(d, s.data);
	}
	// 新しい端末の確認番号はメールで送っていた。ほかの届け方は無いので、ここで終える。
	return error("This device cannot be verified. Sign in with a passkey.", false, 4403);
}
} // namespace
Reply process(AuthDeps &d, const std::string &ticket,
              const std::optional<std::string> &message) {
	auto s = load(d, ticket);
	if (!s)
		return expired();
	if (!message)
		return state("pending_device");
	auto msg = lapilli::json::try_parse(*message);
	if (!msg)
		return error("invalid JSON");
	auto type = str(*msg, "type");
	if (type == "pong")
		return {};
	if (type == "device")
		return device(d, *s, get(*msg, "payload"));
	return error("unknown message type");
}
} // namespace cr::app::composite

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
	auto state = str(*data, "state");
	if (state != "pending_device" && state != "challenge_pending")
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
	if (state == "challenge_pending" && !is_uuid(str(*data, "deviceToken")))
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
void mask(Json &out, const Json &actor) {
	auto email = str(actor, "email");
	auto at = email.find('@');
	if (at == std::string::npos || at == 0 || at + 1 >= email.size())
		return;
	auto local = lapilli::text::to_utf16(email.substr(0, at));
	if (local.front() > 127 || local.back() > 127) {
		out["emailMasked"] = "***" + email.substr(at);
		return;
	}
	std::string masked(1, email.front());
	masked += "***";
	if (at > 2)
		masked += email.at(at - 1);
	out["emailMasked"] = masked + email.substr(at);
}
} // namespace
bool valid_ticket(AuthDeps &d, const std::string &ticket) { return load(d, ticket).has_value(); }
// Do not ignore extra MFA fields or let a caller supply an existing binding, subject or scope.
Json public_action(MfaDeps &d, bool send, const Json &input, const std::optional<std::string> &project,
                   const AuthRequestCtx &ctx) {
	if (!input.is_object())
		throw AppError(400, "Invalid MFA request");
	Json mfa = Json::object(), destination = Json::object();
	for (auto &[k, v] : input.items()) {
		if (k == "mfaToken" || k == "method" || (!send && k == "code"))
			mfa[k] = v;
		else if (!send && (k == "code_challenge" || k == "target" || k == "client_id" || k == "code_audience") &&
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
	if (method == "email" && (!d.mail || !d.config.mfa_mail_configured))
		throw AppError(501, "MFA email delivery is not available in this server build");
	if (send)
		return send_code(d, mfa, project);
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
Json send_code(MfaDeps &d, const Json &input, const std::optional<std::string> &project) {
	auto p = parse_mfa_input(input);
	auto method = require_mfa_method(p);
	if (method == "onsite")
		throw AppError(501, "onsite MFA is not available in this server build");
	send_mfa_challenge_code(d, str(p, "mfaToken"), method, "composite", std::nullopt, project);
	return Json{{"sent", true}};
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
std::string label(const Json &fp) {
	auto os = str(get(fp, "machine"), "os"), browser = str(get(fp, "browser"), "browser"),
	     version = str(get(fp, "browser"), "version");
	if (!browser.empty())
		os += (os.empty() ? "" : " · ") + browser + (version.empty() ? "" : " " + version);
	return os.empty() ? "Unknown device" : os;
}
namespace {
// Compare the exact records rather than a reserialized JSON value. Concurrent sockets
// cannot both complete a login or overwrite a newer attempt count.
bool change(io::Redis &r, const Session &s, const std::string &next, const std::string &device = {},
            const std::string &before = {}, const std::string &after = {}, bool refresh = false) {
	static const std::string script = R"lua(
 if redis.call('GET',KEYS[1])~=ARGV[1] then return 0 end
 if #KEYS==2 then
   if (redis.call('GET',KEYS[2]) or '')~=ARGV[3] then return 0 end
   if ARGV[4]=='' then redis.call('DEL',KEYS[2])
   elseif ARGV[5]=='1' then redis.call('SET',KEYS[2],ARGV[4],'EX',600)
   else redis.call('SET',KEYS[2],ARGV[4],'KEEPTTL') end
 end
 if ARGV[2]=='' then redis.call('DEL',KEYS[1])
 elseif ARGV[2]~=ARGV[1] then redis.call('SET',KEYS[1],ARGV[2],'EX',600) end
 return 1
 )lua";
	std::vector<std::string> keys{s.key};
	if (!device.empty())
		keys.push_back("device_challenge:" + device);
	return r.eval(script, keys, {s.raw, next, before, after, refresh ? "1" : "0"}).integer == 1;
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
		if (!key.empty()) {
			auto row = d.db.query("SELECT storage_slug FROM managed_projects WHERE key=$1 AND is_active AND "
			                      "EXISTS(SELECT 1 FROM jsonb_each(schema_definition->'user_data'->'columns') c WHERE "
			                      "(c.value->>'_deleted') IS DISTINCT FROM 'true')",
			                      {key});
			if (!row.empty())
				d.db.query("INSERT INTO " + project_table(*row.rows[0][0]) +
				               "(user_id) VALUES($1) ON CONFLICT(user_id) DO NOTHING",
				           {owner});
		}
	}
	assert_user_session_current(d.db, d.config, subject);
	auto code = issue_auth_code(d.sessions.redis(), binding, subject);
	return {{Json{{"type", "state"}, {"state", "authenticated"}}, Json{{"type", "authenticated"}, {"authCode", code}}},
	        1000,
	        "done"};
}
Json anomalies(io::Database &db, const std::string &user, const Json &norm, const std::string &ip) {
	auto rows = db.query("SELECT machine_info->>'os',browser_info->>'browser',last_ip FROM trusted_devices WHERE "
	                     "user_id=$1 AND revoked_at IS NULL ORDER BY last_seen_at DESC LIMIT 20",
	                     {user});
	Json result = Json::array({"new_device"});
	if (rows.empty())
		return result;
	auto os = str(norm.at("machine"), "os"), browser = str(norm.at("browser"), "browser");
	bool new_os = !os.empty(), new_browser = !browser.empty(), known_ip = false, has_ip = false;
	for (auto &row : rows.rows) {
		if (row[0] == os)
			new_os = false;
		if (row[1] == browser)
			new_browser = false;
		if (row[2] == ip)
			known_ip = true;
		if (row[2] && !row[2]->empty())
			has_ip = true;
	}
	if (new_os)
		result.push_back("new_os");
	if (new_browser)
		result.push_back("new_browser");
	if (has_ip && !ip.empty() && !known_ip)
		result.push_back("new_ip");
	return result;
}
void deliver(const MailSender &mail, const Json &record) {
	auto to = str(record, "email");
	if (!mail || to.empty())
		throw AppError(501, "Device verification email delivery is not available in this server build");
	auto code = str(record, "code");
	std::string reasons;
	for (auto &reason : record.at("anomalies"))
		reasons += (reasons.empty() ? "" : ", ") + reason.get<std::string>();
	mail({to, "[Cernere] サインイン本人確認コード: " + code,
	      "Cernere へのサインインを検出しました。\n\nデバイス: " + str(record, "label") + "\n差分: " + reasons +
	          "\n\n本人確認コード: " + code +
	          "\n\nこのサインインに心当たりがない場合は、ただちにパスワードを変更してください。\nコードの有効期限は 10 "
	          "分です。"});
}
Reply device(AuthDeps &d, const MailSender &mail, const Session &s, const Json &fp) {
	if ((!get(fp, "machine").is_object() && !get(fp, "browser").is_object()) || (!str(s.data, "deviceToken").empty()))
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
		if (!change(redis, s, ""))
			return expired();
		return finish(d, s.data);
	}
	if (!mail || str(actor, "email").empty())
		return error("Device verification email delivery is not available in this server build", false);
	d.sessions.check_rate_limit("device-challenge:" + user, 5, 600);
	auto token = random_uuid();
	Json record = {{"userId", user}, {"email", actor.at("email")},
	               {"hash", hash},   {"label", label(fp)},
	               {"fp", fp},       {"anomalies", anomalies(d.db, user, norm, ip)}};
	for (auto k : {"ip", "userAgent"})
		if (s.data.contains(k))
			record[k] = s.data.at(k);
	record["attempts"] = 0;
	record["code"] = verification_code();
	record["createdAt"] = core::now_ms();
	Json next = s.data;
	next["state"] = "challenge_pending";
	next["deviceToken"] = token;
	if (!change(redis, s, next.dump(), token, "", record.dump(), true))
		return expired();
	try {
		deliver(mail, record);
	} catch (...) {
		change(redis, {s.key, next.dump(), next}, "", token, record.dump());
		return error("Device verification email delivery failed", false, 4403);
	}
	Json data = {{"deviceToken", token},
	             {"anomalies", record.at("anomalies")},
	             {"codeChannel", "email"},
	             {"deviceLabel", record.at("label")}};
	mask(data, actor);
	return state("challenge_pending", data);
}
Reply challenge(AuthDeps &d, const MailSender &mail, const Session &s, const Json &msg) {
	auto token = str(s.data, "deviceToken");
	if (str(s.data, "state") != "challenge_pending" || token.empty())
		return error("no active challenge", false);
	auto &redis = d.sessions.redis();
	auto raw = redis.get("device_challenge:" + token);
	bool resend = str(msg, "type") == "resend";
	if (!raw)
		return resend ? error("challenge expired", false) : error("Invalid or expired verification token", false, 4403);
	auto rec = lapilli::json::parse(*raw);
	auto user = str(s.data.at("user"), "userId");
	auto norm = normalize(get(rec, "fp"));
	if (str(rec, "userId") != user || get(rec, "email") != get(s.data.at("user"), "email") ||
	    str(rec, "hash") != device_hash(norm) || !get(rec, "attempts").is_number_integer() ||
	    get(rec, "attempts") < 0 || get(rec, "attempts") >= 5 || str(rec, "code").size() != 6)
		return expired();
	if (resend) {
		if (!mail || str(rec, "email").empty())
			return error("Device verification email delivery is not available in this server build", false);
		d.sessions.check_rate_limit("device-challenge:" + user, 5, 600);
		rec["code"] = verification_code();
		if (!change(redis, s, s.raw, token, *raw, rec.dump(), true))
			return expired();
		try {
			deliver(mail, rec);
		} catch (...) {
			change(redis, s, "", token, rec.dump());
			return error("Device verification email delivery failed", false, 4403);
		}
		return state("challenge_pending", Json{{"resent", true}});
	}
	auto code = str(msg, "code");
	if (code.empty())
		return error("code is required");
	if (!lapilli::crypto::constant_time_equal(lapilli::text::js_trim(code), str(rec, "code"))) {
		int attempts = rec.at("attempts").get<int>() + 1;
		rec["attempts"] = attempts;
		if (!change(redis, s, attempts == 5 ? "" : s.raw, token, *raw, attempts == 5 ? "" : rec.dump()))
			return expired();
		if (attempts == 5)
			return error("Too many attempts. Please sign in again.", false, 4403);
		return state("challenge_pending",
		             Json{{"error", "Invalid verification code"}, {"remainingAttempts", 5 - attempts}});
	}
	if (!change(redis, s, "", token, *raw))
		return expired();
	d.db.query("INSERT INTO trusted_devices(id,user_id,device_hash,label,machine_info,browser_info,last_ip) "
	           "VALUES(gen_random_uuid(),$1,$2,$3,$4::jsonb,$5::jsonb,$6) ON CONFLICT(user_id,device_hash) WHERE "
	           "revoked_at IS NULL DO UPDATE SET "
	           "last_seen_at=now(),label=excluded.label,last_ip=coalesce(excluded.last_ip,trusted_devices.last_ip),"
	           "machine_info=excluded.machine_info,browser_info=excluded.browser_info",
	           {user, str(rec, "hash"), str(rec, "label"), norm.at("machine").dump(), norm.at("browser").dump(),
	            s.data.contains("ip") ? io::PgValue(str(s.data, "ip")) : io::PgValue()});
	return finish(d, s.data);
}
} // namespace
Reply process(AuthDeps &d, const MailSender &mail, const std::string &ticket,
              const std::optional<std::string> &message) {
	auto s = load(d, ticket);
	if (!s)
		return expired();
	if (!message) {
		if (str(s->data, "state") == "pending_device")
			return state("pending_device");
		Json data = {{"deviceToken", s->data.at("deviceToken")}};
		mask(data, s->data.at("user"));
		return state("challenge_pending", data);
	}
	auto msg = lapilli::json::try_parse(*message);
	if (!msg)
		return error("invalid JSON");
	auto type = str(*msg, "type");
	if (type == "pong")
		return {};
	if (type == "device")
		return device(d, mail, *s, get(*msg, "payload"));
	if (type == "verify_code" || type == "resend")
		return challenge(d, mail, *s, *msg);
	return error("unknown message type");
}
} // namespace cr::app::composite

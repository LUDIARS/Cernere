// Domain: authentication
// @implements SPEC-PASSKEY-CONTINUE
// @implements SPEC-PASSKEY-ONBOARDING
#include "app/federation_http.hpp"
#include "app/device_proof.hpp"
#include "app/onsite.hpp"
#include "app/device.hpp"
#include "app/recovery.hpp"
#include "app/pairing.hpp"
#include "app/project_dispatch.hpp"
#include "app/consent_flow.hpp"
#include "app/federation.hpp"
#include "lapilli/url.hpp"
#include "app/chain_service.hpp"
#include "app/security_event.hpp"
#include "app/passkey.hpp"
#include "app/vob.hpp"
#include "app/input_uuid.hpp"
#include "app/auth_code.hpp"
#include "app/command_util.hpp"
#include "core/client_ip.hpp"
#include "core/integer.hpp"
#include "core/jwt.hpp"
#include "core/log.hpp"
#include "core/steps.hpp"
#include "core/time.hpp"
#include "core/webauthn.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include <algorithm>
#include <cctype>
#include <set>

namespace cr::app {
namespace {
using namespace lapilli::crypto;
constexpr int ttl = 300;
std::string digest(std::string_view s) { return base64url_encode(sha256_raw(s)); }
std::string nonce() { return base64url_encode(random_bytes(32)); }
std::string str(const Json &j, const char *k) {
	auto it = j.find(k);
	return it != j.end() && it->is_string() ? it->get<std::string>() : "";
}
Json target_json(const ActionTarget &t) {
	return Json{{"userId", t.user}, {"binding", t.binding}, {"action", t.action}, {"resource", t.resource}};
}
} // namespace
std::string http_action_binding(const std::string &token) { return "http:" + digest(token); }
Json issue_action_proof(io::Redis &redis, const ActionTarget &t, int seconds) {
	auto proof = nonce();
	auto record = target_json(t);
	record["issuedAt"] = core::to_iso8601(core::now_ms());
	redis.set_ex("action-proof:" + digest(proof), record.dump(), seconds);
	return Json{{"proof", proof}, {"expiresIn", seconds}};
}
void consume_action_proof(io::Redis &redis, const std::string &proof, const ActionTarget &t) {
	if (proof.size() < 32 || proof.size() > 512)
		throw AppError(403, "Action authentication required");
	auto raw = redis.getdel("action-proof:" + digest(proof));
	if (!raw || raw->empty())
		throw AppError(403, "Action proof is missing, expired, or already used");
	auto record = lapilli::json::try_parse(*raw);
	if (!record || !record->is_object())
		throw AppError(403, "Action proof is invalid");
	const auto expected = target_json(t);
	for (const auto &[key, value] : expected.items())
		if (!record->contains(key) || record->at(key) != value)
			throw AppError(403, "Action proof does not match this operation");
}
namespace {
// action-policy.ts protectedActionSchema, except service.operation (project authority only).
const std::set<std::string> actions{
    "enterprise.save_connection",
    "enterprise.save_identity",
    "enterprise.revoke_user",
    "mfa.manage",
    "device_session.revoke",
    "device_session.revoke_all",
    "account_recovery.issue",
    "account_recovery.revoke",
    "account_recovery.freeze",
    "passkey.register",
    "passkey.delete",
    "passkey.device_link",
    "passkey.pairing_approve",
    "recovery_code.issue",
    "recovery_request.cancel",
    "login_alert.manage",
    "user_access.decide",
    "oauth.link",
    "oauth.unlink",
    "organization.delete",
    "member.remove",
    "member.update_role",
    "project_definition.delete",
    "org_project.disable",
    "user.delete_account",
    "managed_project.delete",
    "managed_project.update_schema",
    "managed_project.rotate_secret",
    "service_connect.relink",
    "delegation.approve",
    "oidc_client.rotate_secret",
    "oidc_client.update_redirect_uris",
    "oidc_client.disable",
    "consent.decide",
    "consent.revoke",
    "oidc_client.update_consent",
    "mcp_connector.create",
    "mcp_connector.update_permissions",
    "mcp_connector.set_active",
    "mcp_grant.revoke",
    "mcp_device.register",
    "mcp_device.revoke",
    "federation.approve",
    "federation.join",
    "federation.set_primary",
    "federation.remove",
    "discord_bot.update",
};
struct Actor {
	std::string id, token;
};
Actor actor(AuthDeps &d, const std::string &header, bool action = false) {
	auto token = core::jwt::extract_bearer(header);
	if (!token)
		throw AppError(401, action ? "Missing bearer token" : "Unauthorized: missing bearer token");
	auto claims = verify_user_token(d.db, d.config, *token, core::now_ms() / 1000);
	return {str(claims, "sub"), *token};
}
core::webauthn::Context context(AuthDeps &d, const std::string &challenge) {
	core::webauthn::Context c{challenge, d.config.rp_id, d.config.webauthn_origins, {}, d.config.legacy_frame_policy};
	auto rows = d.db.query("SELECT key,schema_definition FROM managed_projects WHERE is_active");
	for (const auto &row : rows.rows) {
		auto list = declared_composite_origins(cmd::parse_jsonb(row[1]), *row[0], d.config.is_development);
		c.frames.insert(c.frames.end(), list.begin(), list.end());
	}
	return c;
}
Json descriptors(AuthDeps &d, const std::string &user, bool transports = true) {
	auto rows =
	    d.db.query("SELECT credential_id,transports FROM passkeys WHERE user_id=$1 AND revoked_at IS NULL", {user});
	auto list = Json::array();
	for (auto &row : rows.rows) {
		Json entry{{"id", *row[0]}, {"type", "public-key"}};
		auto t = cmd::parse_jsonb(row[1]);
		if (transports && t.is_array())
			entry["transports"] = t;
		list.push_back(entry);
	}
	return list;
}
Json options(const Config &config, Json allow) {
	Json result{{"rpId", config.rp_id}, {"challenge", nonce()}, {"timeout", 60000}, {"userVerification", "required"}};
	if (!allow.is_null())
		result["allowCredentials"] = allow;
	return result;
}

std::string device(const std::string &ua) {
	auto match = [&](std::initializer_list<std::pair<const char *, const char *>> rules) -> std::string {
		for (auto [key, name] : rules)
			if (ua.find(key) != std::string::npos)
				return name;
		return "";
	};
	auto os = match({{"iPhone", "iPhone"},
	                 {"iPod", "iPhone"},
	                 {"iPad", "iPad"},
	                 {"Android", "Android"},
	                 {"Windows NT", "Windows"},
	                 {"Mac OS X", "macOS"},
	                 {"Macintosh", "macOS"},
	                 {"CrOS", "ChromeOS"},
	                 {"Linux", "Linux"}});
	auto browser = match({{"Edg/", "Edge"},
	                      {"OPR/", "Opera"},
	                      {"Opera", "Opera"},
	                      {"Firefox/", "Firefox"},
	                      {"FxiOS/", "Firefox"},
	                      {"SamsungBrowser/", "Samsung Internet"},
	                      {"Chrome/", "Chrome"},
	                      {"CriOS/", "Chrome"},
	                      {"Safari/", "Safari"}});
	if (browser.empty())
		return os.empty() ? "Unknown device" : os;
	return os.empty() ? browser : browser + " / " + os;
}

Json registration_options(AuthDeps &d, const std::string &id, const Json &existing, const std::string &name,
                          const Json &display) {
	auto challenge = nonce();
	Json algorithms = Json::array();
	for (int alg : {-8, -7, -257})
		algorithms.push_back(Json{{"alg", alg}, {"type", "public-key"}});
	return Json{{"challenge", challenge},
	            {"rp", {{"name", d.config.rp_name}, {"id", d.config.rp_id}}},
	            {"user", {{"id", base64url_encode(id)}, {"name", name}, {"displayName", display}}},
	            {"pubKeyCredParams", algorithms},
	            {"timeout", 60000},
	            {"attestation", "none"},
	            {"excludeCredentials", existing},
	            {"authenticatorSelection",
	             {{"residentKey", "required"}, {"userVerification", "required"}, {"requireResidentKey", true}}},
	            {"extensions", {{"credProps", true}}},
	            {"hints", Json::array()}};
}
void venue_signup(io::Database &db, const std::string &id, const std::string &user = {}) {
	// Precheck before GETDEL. At commit, lock the current kiosk and organization too.
	std::string sql =
	    "SELECT v.place_id FROM venue_registration_challenges v JOIN onsite_kiosks k ON k.lan_id=v.lan_id "
	    "AND k.place_id=v.place_id JOIN organizations o ON o.id::text=v.place_id WHERE v.id=$1 "
	    "AND v.verified_at IS NOT NULL AND v.consumed_at IS NULL AND v.expires_at>clock_timestamp() "
	    "AND k.status='active' AND k.updated_at<=v.verified_at";
	if (!user.empty()) sql += " FOR UPDATE OF v FOR SHARE OF k,o";
	auto rows = db.query(sql, {id});
	auto invalid = AppError(422, "venue_challenge_invalid", "venue_challenge_invalid");
	if (rows.size() != 1) throw invalid;
	if (user.empty()) return;
	auto place = rows.rows.front()[0];
	if (db.query("UPDATE venue_registration_challenges SET consumed_at=clock_timestamp() WHERE id=$1 "
	             "AND consumed_at IS NULL AND expires_at>clock_timestamp() RETURNING id", {id}).empty())
		throw invalid;
	db.query("UPDATE users SET registration_origin='venue',registration_place_id=$2,access_status='active',"
	         "access_revision=1,access_changed_at=now() WHERE id=$1", {user, place});
	db.query("INSERT INTO organization_members(organization_id,user_id,role,joined_at) VALUES($1,$2,'member',now())",
	         {place, user});
	db.query("INSERT INTO access_decisions(id,target_user_id,expected_revision,before_status,after_status,reason_code) "
	         "VALUES($1,$2,0,'pending','active','venue_registration')", {random_uuid(), user});
}
bool owner_origin(const AuthDeps &d, const AuthRequestCtx &ctx) {
	return ctx.origin.starts_with("https://") && ctx.origin == d.config.frontend_url &&
	       std::ranges::find(d.config.webauthn_origins, ctx.origin) != d.config.webauthn_origins.end();
}
Json signup_begin(AuthDeps &d, const Json &p, const AuthRequestCtx &ctx) {
	const bool venue = p.is_object() && p.size() == 1 && p.contains("venueChallengeId");
	if (!p.is_object() || (!p.empty() && !venue))
		throw AppError(400, "Passkey sign-up takes no name or email; set your name after signing in");
	d.sessions.check_rate_limit("passkey-signup:wide:" + core::wide_rate_limit_subject(ctx.ip), 300, 600);
	d.sessions.check_rate_limit("passkey-signup:global", 3000, 600);
	// 会場の Wi-Fi では大勢が同じ接続元になる。会場の確認が済んだ人は、接続元ではなく確認 1 件ごとに数える。
	auto subject = core::rate_limit_subject(ctx.ip);
	if (venue) {
		const auto ticket = str(p, "venueChallengeId");
		if (!is_input_uuid(ticket)) throw AppError(400, "venueChallengeId must be a UUID");
		venue_signup(d.db, ticket);
		subject = "venue:" + lapilli::text::ascii_lower(ticket);
	}
	d.sessions.check_rate_limit("passkey-signup:" + subject, 5, 600);
	const bool first = !d.db.query("SELECT 1 FROM public.first_admin_setup WHERE singleton AND consumed_at IS NULL").empty();
	if (first && (venue || !owner_origin(d, ctx)))
		throw AppError(403, "Direct owner setup required");
	auto user = random_uuid(), id = random_uuid(), label = "Cernere " + user.substr(0, 8);
	auto options = registration_options(d, user, Json::array(), label, label);
	Json pending{{"challenge", options.at("challenge")}, {"userId", user}};
	Json result{{"signupId", id}, {"options", options}};
	if (first) {
		pending["ownerSetup"] = true;
		result["ownerSetup"] = true;
	}
	d.sessions.redis().set_ex("passkey:signup:" + id, pending.dump(), ttl);
	return result;
}
bool is_vob_token(const std::string &token) {
	return token.size() >= 20 && token.size() <= 200 &&
	       std::ranges::all_of(token, [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '-'; });
}
/** 項目の形だけを見る。だめなら 400 で、signupId は使わない。 */
void check_signup_fields(const Json &p) {
	const bool venue = p.contains("venueChallengeId"), linked = p.contains("federation"), from_vob = p.contains("vobToken");
	if (linked && venue)
		throw AppError(400, "A sign-in transfer does not take a venue check");
	if (from_vob && (venue || linked))
		throw AppError(400, "A V.O.B registration link does not take a venue check or a sign-in transfer");
	if (!p.is_object() || p.size() != (venue || linked || from_vob ? 3u : 2u) || !is_input_uuid(str(p, "signupId")) ||
	    !p.contains("response") || !p.at("response").is_object() || (venue && !is_input_uuid(str(p, "venueChallengeId"))) ||
	    (from_vob && !is_vob_token(str(p, "vobToken"))))
		throw AppError(400, "signupId and response are required");
}
struct NewPasskey {
	std::string user;
	core::webauthn::Credential credential;
	std::string transports;
	std::string first_approval;
};
/** begin の記録を使い切り、応答を確かめる。 */
NewPasskey verify_signup(AuthDeps &d, const Json &p) {
	auto raw = d.sessions.redis().getdel("passkey:signup:" + str(p, "signupId"));
	if (!raw)
		throw AppError(400, "Challenge expired or missing - please retry");
	auto pending = lapilli::json::parse(*raw);
	auto challenge = str(pending, "challenge");
	NewPasskey out;
	out.user = str(pending, "userId");
	if (!is_input_uuid(out.user) || challenge.empty())
		throw AppError(400, "Invalid signup challenge");
	const auto &response = p.at("response");
	try {
		if (pending.value("ownerSetup", false)) {
			// The browser computes the same fingerprint locally. Do not accept a
			// digest, role, user id or setup flag supplied by the HTTP caller.
			out.credential = core::webauthn::registration(response, {challenge, d.config.rp_id, {d.config.frontend_url}, {}, false});
			const auto &data = response.at("response");
			out.first_approval = sha256_hex("cernere:first-admin:v1." + str(p, "signupId") + "." +
			                                str(data, "clientDataJSON") + "." + str(data, "attestationObject"));
		} else {
			out.credential = core::webauthn::registration(response, context(d, challenge));
		}
	} catch (const core::webauthn::Invalid &) {
		throw AppError(400, "Passkey registration failed verification");
	}
	auto transports = response.at("response").value("transports", Json::array());
	if (!transports.is_array() || !std::ranges::all_of(transports, [](const Json &t) { return t.is_string(); }))
		throw AppError(400, "Invalid passkey transports");
	out.transports = transports.dump();
	return out;
}
/** 確かめが済んだ登録で、アカウントを作る。 */
Json create_account(AuthDeps &d, const Json &p, const AuthRequestCtx &ctx, const NewPasskey &passkey,
                    const std::optional<vob::SignupPlan> &vob_plan, bool composite, const Json &transfer) {
	const bool venue = p.contains("venueChallengeId"), linked = p.contains("federation");
	const auto &user = passkey.user;
	const auto &cred = passkey.credential;
	Json name = nullptr;
	TokenPair pair;
	bool vob_pending = false;
	const bool first = !passkey.first_approval.empty();
	if (first && (venue || linked || composite || vob_plan || !transfer.is_null() || !owner_origin(d, ctx)))
		throw AppError(403, "Direct owner setup required");
	d.db.transaction([&](io::Database &tx) {
		if (first) {
			// Consume the single reserved slot, account, key, audit and session
			// together. A stale setup request cannot fall back to a normal signup.
			tx.query("LOCK TABLE public.users IN SHARE ROW EXCLUSIVE MODE");
			if (tx.query("UPDATE public.first_admin_setup SET consumed_at=clock_timestamp(), "
			             "approval_sha256=NULL, approved_until=NULL WHERE singleton AND consumed_at IS NULL "
			             "AND approval_sha256=$1 AND approved_until>clock_timestamp() "
			             "AND NOT EXISTS (SELECT 1 FROM public.users) RETURNING singleton",
			             {passkey.first_approval}).empty())
				throw AppError(403, "Initial registration was not approved");
		}
		tx.query("INSERT INTO users(id,login,display_name,display_name_source,role,access_status,registration_origin) "
		         "VALUES($1,'','','unset',$2,$3,'outside_venue')",
		         {user, first ? "admin" : "general", first ? "active" : "pending"});
		if (first)
			tx.query("INSERT INTO security_events(id,user_id,kind,severity,detail) "
			         "VALUES($1,$2,'admin.first_registration','critical','{}'::jsonb)", {random_uuid(), user});
		tx.query("INSERT INTO passkeys(id,user_id,credential_id,public_key,counter,device_type,backed_up,transports,"
		         "aaguid) VALUES($1,$2,$3,decode($4,'hex'),$5,$6,$7,$8::jsonb,$9)",
		         {random_uuid(), user, cred.id, to_hex(cred.cose), std::to_string(cred.counter),
		          cred.multi ? "multiDevice" : "singleDevice", cred.backed_up ? "true" : "false", passkey.transports,
		          cred.aaguid});
		if (vob_plan)
			vob_pending = vob::apply_signup(tx, user, *vob_plan);
		if (venue)
			venue_signup(tx, str(p, "venueChallengeId"), user);
		if (linked)
			name = join_new_device(d, tx, transfer, user);
		if (composite)
			return;
		pair = generate_token_pair(tx, d.config, user, first ? "admin" : "general", std::nullopt, std::nullopt, std::nullopt);
		tx.query("INSERT INTO refresh_sessions(auth_epoch,id,user_id,refresh_token,expires_at) "
		         "VALUES($1,$2,$3,$4,now()+interval '30 days')",
		         {std::to_string(pair.auth_epoch), random_uuid(), user, hash_refresh_token(pair.refresh_token)});
	});
	log_auth_event("user.register", Json{{"userId", user}, {"provider", "passkey"}}, &ctx);
	if (vob_plan) {
		const auto &token = vob_plan->token;
		log_auth_event(vob_pending ? "user.vob_registration.pending" : "user.vob_registration.joined",
		               Json{{"userId", user}, {"placeId", token.organization_id}});
		if (vob_pending)
			vob::send_notice(*d.external, vob_plan->config,
			                 {"pending_signup", token.discord_user_id, token.discord_username, token.guild_joined_at, {}});
	}
	if (composite)
		return Json{{"userId", user}, {"authEpoch", 0}};
	Json account{{"id", user},
	             {"displayName", name},
	             {"email", nullptr},
	             {"role", pair.role},
	             {"needsProfile", !linked},
	             {"federated", linked},
	             {"registrationOrigin", linked ? Json(nullptr) : Json(vob_plan ? "discord_vob" : venue ? "venue" : "outside_venue")}};
	return Json{{"user", account}, {"accessToken", pair.access_token}, {"refreshToken", pair.refresh_token}};
}
Json signup_finish(AuthDeps &d, const Json &p, const AuthRequestCtx &ctx, bool composite = false,
                   const Json &transfer = nullptr) {
	check_signup_fields(p);
	if (p.contains("federation") && transfer.is_null())
		return with_new_device(d, p.at("federation"),
		                       [&](const Json &r) { return signup_finish(d, p, ctx, false, r); });
	std::optional<vob::SignupPlan> vob_plan;
	if (p.contains("vobToken")) {
		vob_plan = vob::find_signup(d.db, d.config, d.external, str(p, "vobToken"));
		bool member = false;
		try {
			member = vob::is_still_member(*d.external, *vob_plan);
		} catch (const std::exception &) {
			core::log::error("[vob] membership could not be confirmed at sign-up");
		}
		if (!member)
			throw vob::invalid_signup_link();
	}
	if (p.contains("venueChallengeId"))
		venue_signup(d.db, str(p, "venueChallengeId"));
	return create_account(d, p, ctx, verify_signup(d, p), vob_plan, composite, transfer);
}
/** 登録リンクからの登録。段は 登録リンク → サーバーの参加 → アカウント。 */
Json finish_vob_signup(AuthDeps d, const Json &p, const AuthRequestCtx &ctx, core::Steps &steps) {
	core::StepSequence stages(steps, steps.root(), {"link-check", "membership", "account"});
	core::StepFailure failure{"database-failed", true}; // 今の段で AppError 以外が出たとき
	std::string refused = "link-invalid";                 // 今の段が断ったとき
	stages.next();
	try {
		const auto plan = vob::find_signup(d.db, d.config, d.external, str(p, "vobToken"));
		stages.next();
		failure = {"membership-unknown", true};
		refused = "not-member";
		if (!vob::is_still_member(*d.external, plan))
			throw vob::invalid_signup_link();
		stages.next();
		failure = {"storage-unavailable", true};
		refused = "ceremony-expired";
		if (!d.sessions.redis().get("passkey:signup:" + str(p, "signupId")))
			throw AppError(400, "Challenge expired or missing - please retry");
		refused = "registration-invalid";
		const auto passkey = verify_signup(d, p);
		failure = {"database-failed", true};
		refused = "link-used";
		auto session = create_account(d, p, ctx, passkey, plan, false, nullptr);
		stages.finish(std::nullopt, core::StepEffect::committed);
		return session;
	} catch (const core::StepStopped &) {
		throw;
	} catch (const AppError &) {
		stages.fail({refused});
		throw;
	} catch (const std::exception &) {
		stages.fail(failure);
		throw;
	}
}

// 台帳の番号。記録に残るので、使い回さない。
constexpr std::uint16_t vob_signup_operation = 0x1301;
constexpr std::int64_t vob_signup_timeout_ms = 10'000;
// 答えに資格情報が入るので、受け取り直す間だけ持つ。
constexpr std::int64_t vob_signup_retain_ms = 60'000;
Json register_begin(AuthDeps &d, const Actor &a, const std::string &proof) {
	auto user = d.db.query("SELECT login,display_name FROM users WHERE id=$1", {a.id});
	if (user.empty())
		throw AppError(401, "Unauthorized: user not found");
	auto existing = descriptors(d, a.id);
	auto &redis = d.sessions.redis();
	if (!existing.empty())
		consume_action_proof(redis, proof, {a.id, http_action_binding(a.token), "passkey.register", a.id});
	auto result = registration_options(d, a.id, existing, *user.rows[0][0], cmd::nullable(user.rows[0][1]));
	redis.set_ex("passkey:challenge:reg:" + a.id, result.at("challenge").get<std::string>(), ttl);
	return result;
}
Json register_finish(AuthDeps &d, const Actor &a, const Json &p) {
	if (!p.contains("response") || !p.at("response").is_object())
		throw AppError(400, "response is required");
	const auto &r = p.at("response");
	auto key = "passkey:challenge:reg:" + a.id;
	auto &redis = d.sessions.redis();
	auto challenge = redis.get(key);
	if (!challenge)
		throw std::runtime_error("Challenge expired or missing — please retry");
	core::webauthn::Credential cred;
	try {
		cred = core::webauthn::registration(r, context(d, *challenge));
	} catch (const core::webauthn::Invalid &) {
		throw AppError(400, "Passkey registration failed verification");
	}
	auto transports = r.at("response").value("transports", Json::array());
	if (!transports.is_array() || !std::ranges::all_of(transports, [](const Json &t) { return t.is_string(); }))
		throw AppError(400, "Invalid passkey transports");
	io::PgValue name;
	Json detail = Json::object();
	if (p.contains("nickname") && p.at("nickname").is_string()) {
		name =
		    lapilli::text::to_utf8(lapilli::text::to_utf16(lapilli::text::js_trim(str(p, "nickname"))).substr(0, 64));
		detail["device"] = *name;
	}
	// Only redeem the challenge that was verified. A new begin must not be erased.
	if (redis
	        .eval("if redis.call('GET',KEYS[1])==ARGV[1] then return redis.call('DEL',KEYS[1]) end return 0", {key},
	              {*challenge})
	        .integer != 1)
		throw std::runtime_error("Challenge expired or missing — please retry");
	const std::string type = cred.multi ? "multiDevice" : "singleDevice";
	d.db.transaction([&](io::Database &tx) {
		tx.query("INSERT INTO "
		         "passkeys(id,user_id,credential_id,public_key,counter,device_type,backed_up,transports,nickname,"
		         "aaguid) VALUES($1,$2,$3,decode($4,'hex'),$5,$6,$7,$8::jsonb,$9,$10)",
		         {random_uuid(), a.id, cred.id, to_hex(cred.cose), std::to_string(cred.counter), type,
		          cred.backed_up ? "true" : "false", transports.dump(), name, cred.aaguid});
		record_security_event(tx, a.id, "passkey.added", detail);
	});
	return Json{{"ok", true},
	            {"credentialId", cred.id},
	            {"nickname", cmd::nullable(name)},
	            {"deviceType", type},
	            {"backedUp", cred.backed_up}};
}

Json login_intent(const Config &c) {
	// PasskeyLoginChallengeStore compares JSON.stringify(intent), including key order.
	return Json{{"binding", nullptr},
	            {"expectedOrigins", c.webauthn_origins},
	            {"embeddingOrigins", nullptr},
	            {"request", nullptr}};
}
Json login_begin(AuthDeps &d, const Json &p, const AuthRequestCtx &ctx, const Json &intent = nullptr, bool browser = false) {
	if (intent.is_null())
		for (auto k : {"client_id", "target", "code_challenge", "code_audience"})
			if (p.contains(k))
				throw AppError(400, "Use composite-login-begin for a Composite ceremony");
	auto ip = core::rate_limit_subject(ctx.ip);
	if (intent.is_null() || browser)
		d.sessions.check_rate_limit("passkey-login:ip:" + ip, 300, 900);
	auto owner = "anon:" + random_uuid();
	auto opts = options(d.config, nullptr);
	Json record{{"version", 1},
	            {"challenge", opts.at("challenge")},
	            {"intent", intent.is_null() ? login_intent(d.config) : intent}};
	d.sessions.redis().set_ex("passkey:challenge:login:" + owner, record.dump(), ttl);
	return Json{{"options", opts}, {"challengeOwner", owner}};
}

struct Verified {
	std::string user, id, previous;
	std::uint32_t counter;
	std::int64_t time;
};
Verified verify(AuthDeps &d, const Json &r, const std::string &challenge, const std::string &actor_id = {},
                const Json &intent = nullptr) {
	auto id = str(r, "id");
	auto row = d.db.query("SELECT user_id,id,counter,encode(public_key,'hex') FROM passkeys WHERE credential_id=$1 AND "
	                      "revoked_at IS NULL LIMIT 1",
	                      {id});
	if (!actor_id.empty() && (row.empty() || row.rows[0][0] != actor_id))
		throw AppError(403, "Passkey does not belong to this user");
	if (row.empty())
		throw AppError(401, "Unauthorized: passkey not registered");
	auto &fields = row.rows[0];
	auto cose = from_hex(*fields[3]);
	if (!cose)
		throw AppError(403, "Passkey verification failed");
	try {
		auto policy = intent.is_null()
		                  ? context(d, challenge)
		                  : core::webauthn::Context{challenge, d.config.rp_id,
		                                            intent.at("expectedOrigins").get<std::vector<std::string>>(),
		                                            intent.at("embeddingOrigins").is_null()
		                                                ? std::vector<std::string>{}
		                                                : intent.at("embeddingOrigins").get<std::vector<std::string>>(),
		                                            d.config.legacy_frame_policy};
		auto count = core::webauthn::assertion(r, policy, *cose, core::require_integer<std::int64_t>(*fields[2]));
		return {*fields[0], *fields[1], *fields[2], count, core::now_ms()};
	} catch (const core::webauthn::Invalid &) {
		if (!actor_id.empty())
			throw AppError(403, "Passkey verification failed");
		throw;
	}
}
void advance(io::Database &db, const Verified &v) {
	if (db.query("UPDATE passkeys SET counter=$1,last_used_at=now() WHERE id=$2 AND user_id=$3 AND revoked_at IS NULL "
	             "AND counter=$4 RETURNING id",
	             {std::to_string(v.counter), v.id, v.user, v.previous})
	        .empty())
		throw AppError(401, "Passkey authorization changed; authenticate again");
}
Json login_finish(AuthDeps &d, const Json &p, const AuthRequestCtx &ctx, const Json &intent = nullptr,
                  std::vector<std::string> *cookies = nullptr) {
	if (!p.contains("response") || !p.at("response").is_object())
		throw AppError(400, "response is required");
	auto owner = cmd::require_str(p, "challengeOwner");
	auto raw = d.sessions.redis().getdel("passkey:challenge:login:" + owner);
	if (!raw)
		throw std::runtime_error("Challenge expired or missing — please retry");
	auto record = lapilli::json::try_parse(*raw);
	if (!record)
		throw std::runtime_error("Invalid passkey challenge");
	if (!record->contains("version") || record->at("version") != 1 || str(*record, "challenge").empty() ||
	    !record->contains("intent") || record->at("intent") != (intent.is_null() ? login_intent(d.config) : intent))
		throw std::runtime_error("Passkey challenge purpose or destination changed");
	auto v = verify(d, p.at("response"), str(*record, "challenge"), {}, intent);
	Json out;
	d.db.transaction([&](io::Database &tx) {
		auto user = tx.query(
		    "SELECT login,display_name,avatar_url,role,mfa_revision,auth_epoch FROM users WHERE id=$1 FOR UPDATE",
		    {v.user});
		if (user.empty())
			throw AppError(401, "Passkey authorization changed; authenticate again");
		advance(tx, v);
		tx.query("UPDATE users SET last_login_at=now(),updated_at=now() WHERE id=$1", {v.user});
		record_security_event(tx, v.user, "session.new", Json{{"device", device(ctx.user_agent)}}, ctx.device_ip);
		const auto &u = user.rows[0];
		Json auth{{"authTime", v.time / 1000},
		          {"authTimeMs", v.time},
		          {"revision", core::require_integer<std::int64_t>(*u[4])},
		          {"amr", Json::array({"pop", "mfa"})}};
		if (!intent.is_null()) {
			out = Json{{"userId", v.user}, {"rootPasskeyId",v.id},
			           {"displayName", cmd::nullable(u[1])},
			           {"email", nullptr},
			           {"role", *u[3]},
			           {"authentication", auth},
			           {"authEpoch", core::require_integer<std::int64_t>(*u[5])}};
			return;
		}
		TokenPair pair;
		const bool persistent =
		    cookies && d.config.device_sessions_enabled && p.contains("deviceSession") && p.at("deviceSession") == true;
		if (persistent) {
			pair = browser_device::issue(tx, d.config, ctx, v.user, v.id, auth, core::require_integer<std::int64_t>(*u[5]), *cookies);
		} else {
			pair = generate_token_pair(tx, d.config, v.user, *u[3], auth, core::require_integer<std::int64_t>(*u[5]), std::nullopt);
			tx.query("INSERT INTO refresh_sessions(auth_epoch,id,user_id,refresh_token,expires_at,authentication) "
			         "VALUES($1,$2,$3,$4,$5,$6::jsonb)",
			         {std::to_string(pair.auth_epoch), random_uuid(), v.user, hash_refresh_token(pair.refresh_token),
			          core::to_iso8601(core::now_ms() + 30LL * 86400000), auth.dump()});
		}
		Json result{{"id", v.user},
		            {"login", cmd::nullable(u[0])},
		            {"displayName", cmd::nullable(u[1])},
		            {"email", nullptr},
		            {"role", pair.role},
		            {"avatarUrl", cmd::nullable(u[2])}};
		out = Json{{"user", result}, {"accessToken", pair.access_token}, {"refreshToken", pair.refresh_token}};
		if (persistent)
			out["deviceSession"] = true;
	});
	log_auth_event("user.login", Json{{"userId", v.user}, {"provider", "passkey"}}, &ctx);
	return out;
}
Json begin_action(AuthDeps &d, const Json &p, const std::string &header) {
	auto action = str(p, "action"), resource = lapilli::text::js_trim(str(p, "resource"));
	bool ws = p.contains("sessionId");
	if (!actions.contains(action) || resource.empty() || lapilli::text::to_utf16(resource).size() > 512 ||
	    p.size() != (ws ? 3u : 2u) || (ws && !is_input_uuid(str(p, "sessionId"))))
		throw AppError(400, "A supported action and resource are required");
	auto a = actor(d, header, true);
	if (action == "delegation.approve") {
		if (!ws || !d.config.connect_owner || d.config.connect_owner->user != a.id || resource.size() != 64 ||
		    resource.find_first_not_of("0123456789abcdef") != std::string::npos)
			throw AppError(403, "Delegation refused");
		const auto session = d.sessions.get_session(str(p, "sessionId"));
		const auto preview = d.sessions.redis().get("delegation:pending:" + resource);
		if (!session || session->user_id != a.id || !preview || sha256_hex(*preview) != resource ||
		    str(lapilli::json::parse_strict(*preview), "sessionDigest") != sha256_hex(session->id + "/" + session->access_token))
			throw AppError(403, "Delegation refused");
	}
	d.sessions.check_rate_limit("action-auth:" + a.id, 30, ttl);
	auto allow = descriptors(d, a.id);
	if (allow.empty())
		throw AppError(403, "A passkey must be registered before this action can be authorized");
	auto opts = options(d.config, allow);
	auto ceremony = random_uuid();
	Json pending{{"challenge", opts.at("challenge")}, {"userId", a.id}};
	if (ws)
		pending["targetSessionId"] = p.at("sessionId");
	pending["action"] = action;
	pending["resource"] = resource;
	d.sessions.redis().set_ex("action-auth:challenge:" + ceremony, pending.dump(), ttl);
	return Json{{"ceremonyId", ceremony}, {"options", opts}};
}
Json finish_action(AuthDeps &d, const Json &p, const std::string &header) {
	auto ceremony = str(p, "ceremonyId");
	if (p.size() != 2 || !is_input_uuid(ceremony) || !p.contains("response") || str(p.at("response"), "id").empty() ||
	    lapilli::text::to_utf16(str(p.at("response"), "id")).size() > 2048)
		throw AppError(400, "ceremonyId and response are required");
	auto a = actor(d, header, true);
	auto &redis = d.sessions.redis();
	auto raw = redis.getdel("action-auth:challenge:" + ceremony);
	if (!raw)
		throw AppError(403, "Action authentication challenge expired or already used");
	auto pending = lapilli::json::try_parse(*raw);
	if (!pending || !actions.contains(str(*pending, "action")) || str(*pending, "resource").empty() ||
	    str(*pending, "challenge").empty() ||
	    (pending->contains("targetSessionId") && !is_input_uuid(str(*pending, "targetSessionId"))))
		throw AppError(403, "Action authentication challenge is invalid");
	if (str(*pending, "userId") != a.id)
		throw AppError(403, "Action authentication does not belong to this session");
	auto v = verify(d, p.at("response"), str(*pending, "challenge"), a.id);
	advance(d.db, v);
	auto session = str(*pending, "targetSessionId");
	return issue_action_proof(redis, {a.id, session.empty() ? http_action_binding(a.token) : "ws:" + session,
	                                  str(*pending, "action"), str(*pending, "resource")});
}
// Ex #7 accepts a literal "owner", not a Cr user id. Require all three:
// operator-pinned identity, direct active admin and ownership of the pinned organization.
Json bind_owner(io::Database &db, const Config &config, const std::string &token) {
	const auto &policy = *config.concordia_bind;
	auto claims = verify_user_token(db, config, token, core::now_ms() / 1000);
	if (str(claims, "sub") != policy.user || str(claims, "role") != "admin" ||
	    !claims.contains("authEpoch") || !claims.contains("mfaRevision") ||
	    !claims.contains("authentication") || !claims.at("authentication").is_object() ||
	    claims.at("authentication").at("amr") != Json::array({"pop", "mfa"}) ||
	    db.query("SELECT 1 FROM users u JOIN organization_members m ON u.id=m.user_id "
	             "WHERE u.id=$1 AND u.access_status='active' AND u.role='admin' "
	             "AND m.organization_id=$2 AND m.role='owner' AND u.auth_epoch=$3 AND u.mfa_revision=$4 "
	             "AND NOT EXISTS "
	             "(SELECT 1 FROM account_federation_members fm JOIN account_federations f "
	             "ON f.id=fm.federation_id WHERE fm.user_id=u.id AND f.primary_user_id<>u.id) "
	             "FOR SHARE OF u,m", {policy.user, policy.organization, claims.at("authEpoch").dump(),
	                                  claims.at("mfaRevision").dump()}).empty())
		throw AppError(403, "Owner passkey session required");
	return claims;
}

// Ex #9 requires every replacement snapshot to retain all previous revocations.
// Keep append-only owner events in PostgreSQL, independent of Redis eviction.
// No bearer, key, credential id or assertion is stored in the event detail.
std::string grant_evidence(const Json &session, const std::string &jti, const std::string &passkey) {
	return digest(Json::array({jti, passkey, session.at("authEpoch"), session.at("mfaRevision")}).dump());
}
void settings_event(io::Database &tx, const std::string &user, const std::string &id, const std::string &kind,
                    const Json &detail) {
	tx.query("INSERT INTO security_events(id,user_id,kind,severity,detail) VALUES($1,$2,$3,'high',$4::jsonb)",
	         {id, user, kind, detail.dump()});
}
bool current_evidence(io::Database &tx, const Json &session, const std::string &id, const Json &detail) {
	auto rows = tx.query("SELECT id FROM passkeys WHERE user_id=$1 AND revoked_at IS NULL FOR SHARE",
	                     {str(session,"sub")});
	for (const auto &row : rows.rows)
		if (grant_evidence(session, id, *row[0]) == str(detail,"proof")) return true;
	return false;
}
void revoke_settings(io::Database &tx, const std::string &user, const std::string &id) {
	settings_event(tx, user, random_uuid(), "settings.concordia.revoked", Json{{"grant",id}});
}
Json issuer_snapshot(io::Database &tx, const Json &session, const core::paseto::Keyset &keys,
                     const std::string &pin, std::int64_t now, std::int64_t expires) {
	const auto user = str(session,"sub");
	const auto last = tx.query("SELECT detail FROM security_events WHERE user_id=$1 AND kind='settings.concordia.issued' "
	                           "AND detail->>'action'='authorize-concordia-mode' "
	                           "ORDER BY (detail->>'issued')::bigint DESC LIMIT 1", {user});
	if (!last.empty()) {
		const auto prior = lapilli::json::parse(*last.rows[0][0]);
		if (prior.at("pin") != pin || prior.at("issued").get<std::int64_t>() >= now ||
		    prior.at("expires").get<std::int64_t>() > expires)
			throw AppError(409, "Settings issuer cannot change or move backwards");
	}
	auto revoked = Json::array();
	auto history = tx.query("SELECT detail->>'grant' FROM security_events WHERE user_id=$1 "
	                        "AND kind='settings.concordia.revoked' ORDER BY created_at,id LIMIT 129", {user});
	for (const auto &row : history.rows) {
		if (!row[0] || !is_input_uuid(*row[0])) throw AppError(409, "Invalid settings revocation history");
		revoked.push_back(*row[0]);
	}
	// A session generation change or root passkey removal also invalidates still-live grants.
	auto issued = tx.query("SELECT id,detail FROM security_events WHERE user_id=$1 AND kind='settings.concordia.issued' "
	                       "AND (detail->>'expires')::bigint>$2", {user, std::to_string(now)});
	for (const auto &row : issued.rows) {
		const auto &id = *row[0];
		if (std::find(revoked.begin(), revoked.end(), Json(id)) == revoked.end() &&
		    !current_evidence(tx, session, id, lapilli::json::parse(*row[1]))) {
			revoke_settings(tx, user, id);
			revoked.push_back(id);
		}
	}
	if (revoked.size() > 128) throw AppError(409, "Settings revocation history exceeds snapshot capacity");
	auto key = Json{{"kid",keys.kid},{"public_key",base64_encode(keys.public_key)}};
	return Json{{"keys",Json::array({key})},{"revoked",revoked},{"validUntil",core::to_iso8601(expires)}};
}

// The second ceremony cannot extend or switch the locally approved issuer.
// Ex still has to accept and install the signed authorization independently.
std::int64_t approved_until(io::Database &tx, const Json &session, const std::string &pin) {
	const auto last = tx.query(
	    "SELECT detail,(SELECT count(*) FROM security_events WHERE user_id=$1 AND kind='settings.concordia.revoked') "
	    "FROM security_events WHERE user_id=$1 AND kind='settings.concordia.issued' "
	    "AND detail->>'action'='authorize-concordia-mode' ORDER BY (detail->>'issued')::bigint DESC LIMIT 1",
	    {str(session,"sub")});
	if (!last.empty()) {
		const auto prior = lapilli::json::parse(*last.rows[0][0]);
		if (prior.at("pin") == pin && prior.at("revocationCount").dump() == *last.rows[0][1] &&
		    current_evidence(tx, session, str(prior,"jti"), prior))
			return prior.at("expires").get<std::int64_t>();
	}
	throw AppError(409, "Fresh Concordia authorization required");
}

Json concordia_bind(AuthDeps &d, const std::string &path, const Json &p, const std::string &header,
                    const AuthRequestCtx &ctx) {
	if (!d.config.concordia_bind || !d.config.paseto)
		throw AppError(404, "Not found");
	if (ctx.origin.empty() || ctx.origin != d.config.frontend_url || !ctx.query.empty())
		throw AppError(403, "First-party owner request required");
	const auto token = core::jwt::extract_bearer(header);
	if (!token) throw AppError(401, "Missing bearer token");
	const auto session = bind_owner(d.db, d.config, *token);
	const auto &policy = *d.config.concordia_bind;
	const auto &keys = *d.config.paseto;
	auto &redis = d.sessions.redis();
	const bool approval = path.starts_with("action/concordia-authorize-");
	const std::string action = approval ? "authorize-concordia-mode" : "bind-concordia-mode";
	const auto pin = digest(Json::array({policy.site,keys.kid,base64_encode(keys.public_key)}).dump());
	const Json target{{"iss", "cernere"}, {"aud", "excubitor"}, {"kind", "settings"}, {"sub", "owner"},
	                  {"scope", Json::array({"vault:manage"})}, {"service", "concordia"}, {"site", policy.site},
	                  {"action", action}, {"key", "CONCORDIA_MODE"}, {"valueSha256", sha256_hex("org")}};
	const auto binding = digest(Json::array({target, policy.user, policy.organization, keys.kid,
	                                         digest(keys.public_key), ctx.origin, d.config.rp_id}).dump());
	const std::string challenges = "settings:bind:challenge:";
	// Serialize snapshot creation with revocation and re-read identity under the same owner lock.
	auto lock_owner = [&](io::Database &tx) {
		tx.query("SELECT id FROM users WHERE id=$1 FOR UPDATE", {policy.user});
		bind_owner(tx, d.config, *token);
	};
	if (path.ends_with("-status") || path.ends_with("-revoke")) {
		const auto id = str(p, "jti");
		if (p.size() != 1 || !is_input_uuid(id)) throw AppError(400, "Expected only jti");
		bool active = false;
		d.db.transaction([&](io::Database &tx) {
			lock_owner(tx);
			const auto row = tx.query(
			    "SELECT detail FROM security_events WHERE id=$1 AND user_id=$2 AND kind='settings.concordia.issued' "
			    "AND detail->>'action'=$3 AND detail->>'pin'=$4 AND NOT EXISTS "
			    "(SELECT 1 FROM security_events WHERE user_id=$2 AND kind='settings.concordia.revoked' "
			    "AND detail->>'grant'=$1::uuid::text)", {id,policy.user,action,pin});
			if (row.empty()) return;
			const auto record = lapilli::json::parse(*row.rows[0][0]);
			if (path.ends_with("-revoke")) revoke_settings(tx, policy.user, str(record,"jti"));
			else active = core::now_ms() < record.at("expires").get<std::int64_t>() &&
			              current_evidence(tx, session, str(record,"jti"), record);
		});
		return Json{{"jti", id}, {"active", active}};
	}
	const auto request = digest(binding + http_action_binding(*token));
	if (path.ends_with("-begin")) {
		if (!p.empty()) throw AppError(400, "Expected an empty object");
		d.sessions.check_rate_limit("settings:" + action + ":" + policy.user, 10, ttl);
		auto allow = descriptors(d, policy.user);
		if (allow.empty()) throw AppError(403, "Owner passkey required");
		auto opts = options(d.config, allow);
		const auto id = random_uuid();
		Json pending{{"challenge", opts.at("challenge")}, {"request", request}};
		redis.set_ex(challenges + id, pending.dump(), 60);
		return Json{{"ceremonyId", id}, {"options", opts}, {"target", target}};
	}
	const auto id = str(p, "ceremonyId");
	if (p.size() != 2 || !is_input_uuid(id) || !p.contains("response") || str(p.at("response"), "id").empty())
		throw AppError(400, "Expected ceremonyId and response");
	auto pending = lapilli::json::try_parse(redis.getdel(challenges + id).value_or(""));
	if (!pending || str(*pending, "request") != request || str(*pending, "challenge").empty())
		throw AppError(403, "Invalid or expired owner challenge");
	Json intent{{"expectedOrigins", Json::array({ctx.origin})}, {"embeddingOrigins", Json::array()}};
	auto v = verify(d, p.at("response"), str(*pending, "challenge"), policy.user, intent);
	Json out;
	d.db.transaction([&](io::Database &tx) {
		lock_owner(tx);
		advance(tx, v);
		const auto now = core::now_ms();
		const auto session_end = session.at("exp").get<std::int64_t>();
		std::int64_t expires = session_end > now / 1000 + 120 ? now + 120000 : session_end * 1000;
		if (!approval) {
			expires = std::min(expires, approved_until(tx, session, pin));
			if (expires <= now) throw AppError(409, "Fresh Concordia authorization required");
		}
		if (expires <= now) throw AppError(401, "Expired session");
		auto grant = target;
		const auto jti = random_uuid();
		grant["jti"] = jti;
		grant["iat"] = core::to_iso8601(now);
		grant["exp"] = core::to_iso8601(expires);
		if (approval) grant["runtimeIssuer"] = issuer_snapshot(tx, session, keys, pin, now, expires);
		settings_event(tx, policy.user, jti, "settings.concordia.issued",
		               Json{{"pin",pin},{"action",action},{"issued",now},{"expires",expires},{"jti",jti},
		                    {"revocationCount",approval ? grant.at("runtimeIssuer").at("revoked").size() : 0},
		                    {"proof",grant_evidence(session,jti,v.id)}});
		out = Json{{"token", core::paseto::sign(keys, grant)}, {"jti", jti}, {"expiresAt", grant.at("exp")}};
	});
	return out;
}
Json remove_key(AuthDeps &d, const Actor &a, const Json &p, const std::string &proof) {
	auto id = cmd::require_str(p, "id");
	consume_action_proof(d.sessions.redis(), proof, {a.id, http_action_binding(a.token), "passkey.delete", id});
	d.db.transaction([&](io::Database &tx) {
		tx.query("SELECT id FROM users WHERE id=$1 FOR UPDATE", {a.id});
		auto active = tx.query("SELECT id FROM passkeys WHERE user_id=$1 AND revoked_at IS NULL", {a.id});
		if (std::ranges::none_of(active.rows, [&](const auto &row) { return row[0] == id; }))
			throw AppError(404, "Passkey not found");
		if (active.size() <= 1)
			throw AppError(409, "The final passkey cannot be deleted");
		auto changed = tx.query(
		    "UPDATE passkeys SET revoked_at=now() WHERE id=$1 AND user_id=$2 AND revoked_at IS NULL RETURNING id",
		    {id, a.id});
		if (changed.empty())
			throw AppError(404, "Passkey not found");
		tx.query(
		    "UPDATE device_credentials SET revoked_at=now(), revoked_reason='passkey_revoked' WHERE root_passkey_id=$1",
		    {id});
		record_security_event(tx, a.id, "passkey.removed", Json::object());
	});
	return Json{{"ok", true}, {"removed", 1}};
}
Json list_keys(AuthDeps &d, const Actor &a) {
	auto rows = d.db.query("SELECT id,credential_id,nickname,device_type,backed_up,aaguid," + cmd::iso("created_at") +
	                           "," + cmd::iso("last_used_at") +
	                           " FROM passkeys WHERE user_id=$1 AND revoked_at IS NULL ORDER BY created_at DESC",
	                       {a.id});
	Json items = Json::array();
	for (const auto &row : rows.rows)
		items.push_back(Json{{"id", *row[0]},
		                     {"credentialId", *row[1]},
		                     {"nickname", cmd::nullable(row[2])},
		                     {"deviceType", *row[3]},
		                     {"backedUp", row[4] == "t"},
		                     {"aaguid", cmd::nullable(row[5])},
		                     {"createdAt", cmd::nullable(row[6])},
		                     {"lastUsedAt", cmd::nullable(row[7])}});
	return Json{{"items", items}};
}
} // namespace
namespace {
Json project_intent(AuthDeps &d, const std::string &project, const Json &p) {
	if (p.contains("devicePublicKey"))
		throw AppError(501, "Device sessions are not available in this server build");
	if (!p.contains("code_challenge") || !is_pkce_s256_challenge(p.at("code_challenge")))
		throw AppError(400, "S256 code_challenge is required");
	auto client = cmd::require_str(p, "client_id"), target = cmd::require_str(p, "target");
	auto dest = project_composite_target(d.db, d.config, client, target);
	if (dest.schema_definition.contains("onsite_mfa")) {
		const auto &onsite = dest.schema_definition.at("onsite_mfa");
		if (!onsite.contains("required") || onsite.at("required") != false)
			throw AppError(501, "onsite MFA is not available in this server build");
	}
	if (dest.key != project)
		throw AppError(401, "Invalid Composite destination");
	registered_hub_url(dest.schema_definition, project, d.config.is_development);
	auto url = lapilli::url::parse(target);
	if (!url)
		throw AppError(401, "Invalid Composite destination");
	auto origin = url->origin();
	Json binding = {{"audience", "service"},
	                {"projectKey", project},
	                {"origin", origin},
	                {"codeChallenge", p.at("code_challenge")}};
	if (str(p, "code_audience") == "kiosk") {
		auto scopes = declared_service_scopes(dest.schema_definition);
		if (std::find(scopes.begin(), scopes.end(), "auth-code:kiosk-exchange") == scopes.end())
			throw AppError(401, "Invalid Composite destination");
		binding = Json{{"audience", "kiosk"}, {"projectKey", project}};
	} else if (p.contains("code_audience") && p.at("code_audience") != "service")
		throw AppError(400, "Invalid authorization code audience");
	Json request = {{"target", target},
	                {"targetMode", str(p, "targetMode") == "redirect" ? "redirect" : "post_message"},
	                {"state", str(p, "state")},
	                {"codeChallenge", p.at("code_challenge")}};
	return Json{{"binding", binding},
	            {"expectedOrigins", Json::array({origin})},
	            {"embeddingOrigins", Json::array({origin})},
	            {"request", request}};
}
Json browser_intent(AuthDeps &d, const Json &p, const AuthRequestCtx &ctx) {
	if (!p.contains("code_challenge") || !is_pkce_s256_challenge(p.at("code_challenge")))
		throw AppError(400, "S256 code_challenge is required");
	auto target = str(p, "target"), client = str(p, "client_id");
	auto mode = str(p, "targetMode"), state = str(p, "state");
	if ((p.contains("target") && !p.at("target").is_string()) || target.size() > 2048 || client.size() > 512 ||
	    target.contains('\0') || client.contains('\0') ||
	    (p.contains("targetMode") && mode != "post_message" && mode != "redirect") ||
	    (p.contains("state") && (!p.at("state").is_string() || state.size() > 512)))
		throw AppError(400, "Invalid Composite request");
	auto request = Json{{"target", target},
	                    {"targetMode", mode == "redirect" ? mode : "post_message"},
	                    {"state", state},
	                    {"codeChallenge", p.at("code_challenge")}};
	if (target.empty()) {
		if (p.contains("client_id") || p.contains("devicePublicKey") || p.contains("code_audience") ||
		    !is_cernere_frontend_origin(d.config, ctx.origin) ||
		    lapilli::url::parse(ctx.origin)->origin() != ctx.origin)
			throw AppError(401, "Invalid Composite destination");
		Json intent = login_intent(d.config);
		intent["binding"] =
		    Json{{"audience", "cernere"}, {"origin", ctx.origin}, {"codeChallenge", p.at("code_challenge")}};
		intent["request"] = request;
		return intent;
	}
	if (client.empty())
		throw AppError(400, "client_id and target are required");
	if (p.contains("code_audience") && p.at("code_audience") != "service")
		throw AppError(400, "Invalid authorization code audience");
	auto dest = project_composite_target(d.db, d.config, client, target);
	if (onsite_requirement(dest.schema_definition))
		throw AppError(501, "Use the onsite login for this service");
	registered_hub_url(dest.schema_definition, dest.key, d.config.is_development);
	auto origin = lapilli::url::parse(target)->origin();
	if (ctx.origin != origin && std::find(d.config.webauthn_origins.begin(), d.config.webauthn_origins.end(),
	                                      ctx.origin) == d.config.webauthn_origins.end())
		throw AppError(403, "Passkey ceremony origin does not match the destination");
	Json binding{{"audience", "service"},
	             {"projectKey", dest.key},
	             {"origin", origin},
	             {"codeChallenge", p.at("code_challenge")}};
	// Node compares JSON.stringify(intent), including insertion order.
	Json intent{{"binding", binding}, {"expectedOrigins", Json::array({ctx.origin})}};
	if (p.contains("devicePublicKey"))
		intent["devicePublicKey"] = p.at("devicePublicKey");
	intent["embeddingOrigins"] = Json::array({origin});
	intent["request"] = request;
	return intent;
}
HttpReply browser_login(AuthDeps &d, const Json &p, const AuthRequestCtx &ctx, bool begin, bool proof, bool signup) {
	auto intent = browser_intent(d, p, ctx);
	const auto &binding = intent.at("binding");
	auto project = str(binding, "projectKey");
	Json account;
	std::string tag;
	if (proof) {
		if (project.empty() || p.contains("devicePublicKey"))
			throw AppError(400, "Service request required");
		tag = device_proof::tag(d.config, ctx);
		account = device_proof::verify(d, p, binding, tag, begin);
		if (begin)
			return {200, account, {}, {}};
	} else if (signup) {
		if (p.contains("federation"))
			throw AppError(400, "Finish the sign-in transfer in Cernere");
		if (!is_cernere_frontend_origin(d.config, ctx.origin))
			throw AppError(403, "Origin is not allowed");
		auto registration = p;
		for (auto k : {"target", "targetMode", "client_id", "code_challenge", "state", "code_audience"})
			registration.erase(k);
		account = signup_finish(d, registration, ctx, true);
	} else {
		if (p.contains("devicePublicKey")) {
			tag = device_proof::tag(d.config, ctx);
			device_proof::validate_key(str(p, "devicePublicKey"));
		}
		if (begin)
			return {200, login_begin(d, p, ctx, intent, true), {}, {}};
		account = login_finish(d, p, ctx, intent);
	}
	try {
		auto user = str(account, "userId");
		auto state = current_user_state(d.db, user);
		Json subject{{"sub", user},
		             {"role", state.role},
		             {"mfaRevision", state.mfa_revision},
		             {"authEpoch", account.at("authEpoch")}};
		for (auto k : {"authentication", "deviceId"})
			if (account.contains(k))
				subject[k] = account.at(k);
		assert_user_session_current(d.db, d.config, subject, project);
		if (!project.empty()) {
			require_service_access(d.db, user);
			auto identity = load_service_identity(d.db, user);
			if (!identity)
				throw AppError(401, "User not found");
			account["role"] = state.role;
			account["displayName"] = identity->display_name;
			account["email"] = nullptr;
			auto cont =
			    str(p, "targetMode") == "redirect"
			        ? Json{{"kind", "redirect"}, {"url", p.at("target")}, {"state", str(p, "state")}}
			        : Json{{"kind", "post_message"}, {"origin", binding.at("origin")}, {"state", str(p, "state")}};
			if (auto denied = service_consent_gate(d, account, binding, "browser", cont))
				return {403, *denied, {}, {}};
		}
		Json out = Json::object();
		if (intent.contains("devicePublicKey"))
			out["deviceId"] = device_proof::enroll(d, intent, account, tag);
		assert_user_session_current(d.db, d.config, subject, project);
		out["authCode"] = issue_auth_code(d.sessions.redis(), binding, subject);
		return {signup ? 201 : 200, out, {}, {}};
	} catch (const std::exception &) {
		if (!signup)
			throw;
		throw AppError(
		    409,
		    "Account creation completed, but sign-in completion failed. Return to login and use your new passkey.");
	}
}
Json project_login(ProjectCommandContext &ctx, const Json &p, bool finish) {
	SessionStore sessions(ctx.redis, ctx.db, ctx.config);
	AuthDeps deps{ctx.db, sessions, ctx.config, &ctx.projects};
	auto intent = project_intent(deps, ctx.project_key, p);
	if (!finish) {
		auto scope = "passkey-login:project:" + ctx.project_key;
		sessions.check_rate_limit(scope, 3000, 900);
		if (auto hint = core::normalize_ip(str(p, "clientIp")))
			sessions.check_rate_limit(scope + ":client:" + core::rate_limit_subject(hint), 30, 900);
		return login_begin(deps, p, {}, intent);
	}
	auto actor = login_finish(deps, p, {}, intent);
	auto &binding = intent.at("binding");
	auto user = str(actor, "userId");
	auto owner = require_service_access(ctx.db, user).subject;
	if (binding.at("audience") == "service") {
		if (auto blocked = service_consent_gate(deps, actor, binding, "service", nullptr))
			return *blocked;
	}
	auto state = current_user_state(ctx.db, user);
	Json subject = {{"sub", user},
	                {"role", state.role},
	                {"mfaRevision", state.mfa_revision},
	                {"authEpoch", actor.at("authEpoch")},
	                {"authentication", actor.at("authentication")}};
	assert_user_session_current(ctx.db, ctx.config, subject);
	ensure_user_project_row(ctx.db, ctx.project_key, owner);
	return Json{{"authCode", issue_auth_code(ctx.redis, binding, subject)}};
}
} // namespace
void register_project_passkeys(ProjectDispatcher &dispatcher) {
	for (bool finish : {false, true}) {
		dispatcher.add("auth", finish ? "passkey-login-finish" : "passkey-login-begin",
		               [finish](ProjectCommandContext &ctx, const Json &p) {
			               try {
				               return project_login(ctx, p, finish);
			               } catch (const std::exception &e) {
				               static const std::set<std::string> allowed = {
				                   "Rate limit exceeded. Please try again later.",
				                   "This account is waiting for approval. Request access from Cernere.",
				                   "This account is locked.",
				                   "response is required",
				                   "challengeOwner is required",
				                   "Challenge expired or missing — please retry",
				                   "Unauthorized: passkey not registered",
				                   "Unauthorized: passkey signature failed"};
				               if (allowed.contains(e.what()))
					               throw;
				               throw AppError(400, "Passkey authentication failed");
			               }
		               });
		dispatcher.add("auth", finish ? "passkey-signup-finish" : "passkey-signup-begin",
		               [](ProjectCommandContext &, const Json &) -> Json {
			               throw AppError(410, "Create the account in the Cernere sign-in window",
			                              "signup_moved_to_popup");
		               });
	}
	// ログインはパスキーだけ。Cloudflare Access の assertion と、パスワードの続きの MFA でもログインできない。
	for (const auto &[action, method] : {std::pair{"login", "password"}, {"register", "password"}, {"mfa-verify", "mfa"},
	                                     {"edge_assertion", "cloudflare_access"}})
		dispatcher.add("auth", action, [method](ProjectCommandContext &, const Json &) -> Json {
			throw AppError(410, std::string("This sign-in method has been retired. Sign in with a passkey. (") + method + ")",
			               "login_method_retired");
		});
}
Json recovery::registration_options(AuthDeps &d, const std::string &user, const std::string &label) {
	return cr::app::registration_options(d, user, Json::array(), label, label);
}
Json recovery::confirmation_options(const Config &config) { return options(config, nullptr); }
Json pairing::options(AuthDeps &d, const std::string &user, const std::string &label) {
	return registration_options(d, user, descriptors(d, user), label, label);
}
std::string pairing::device_label(const std::string &ua) { return device(ua); }
void register_signup_chain(chain::Service &chains, const AuthDeps &d) {
	chain::Definition out;
	out.operation.operation = vob_signup_operation;
	out.operation.root_name = "passkey-signup";
	out.operation.timeout_ms = vob_signup_timeout_ms;
	out.operation.retain_ms = vob_signup_retain_ms;
	out.operation.durable = true;
	out.operation.status_only = true;
	out.operation.required_units = 4;
	out.operation.required_depth = 2;
	out.path = "/api/passkey-signup/finish";
	out.prepare_guest = [d](const AuthRequestCtx &ctx, const Json &fields) {
		check_signup_fields(fields);
		if (!fields.contains("vobToken"))
			throw AppError(400, "vobToken is required; use /api/auth/passkey/signup-finish without it");
		const auto id = lapilli::text::ascii_lower(str(fields, "signupId"));
		d.sessions.check_rate_limit("passkey-signup-chain:" + core::wide_rate_limit_subject(ctx.ip), 300, 600);
		d.sessions.check_rate_limit("passkey-signup-chain:" + id, 5, ttl);
		// begin を通った人だけを受け付ける (ログインしていない人に、記録を作らせない)。
		if (!d.sessions.redis().get("passkey:signup:" + id))
			throw AppError(400, "Challenge expired or missing - please retry");
		return chain::Job{[d, fields, ctx](core::Steps &steps) { return finish_vob_signup(d, fields, ctx, steps); },
		                  "passkey-signup:" + id};
	};
	chains.add(std::move(out));
}
HttpReply passkey_route(AuthDeps &d, const std::string &path, const std::string &body, const std::string &header,
                        const AuthRequestCtx &ctx) {
	auto reply = [](Json j, int status = 200) { return HttpReply{status, std::move(j), {}, {}}; };
	auto parsed = lapilli::json::try_parse(body.empty() ? "{}" : body);
	if (path == "action/concordia-bind-begin" || path == "action/concordia-bind-finish" ||
	    path == "action/concordia-bind-status" || path == "action/concordia-bind-revoke" ||
	    path == "action/concordia-authorize-begin" || path == "action/concordia-authorize-finish" ||
	    path == "action/concordia-authorize-status" || path == "action/concordia-authorize-revoke") {
		if (body.empty() || !parsed || !parsed->is_object()) throw AppError(400, "Expected a JSON object");
		return reply(concordia_bind(d, path, *parsed, header, ctx));
	}
	if (path.starts_with("action/")) {
		if (path != "action/begin" && path != "action/finish")
			return reply(Json{{"error", "Unknown action auth phase: " + path.substr(7)}}, 404);
		if (!parsed)
			throw AppError(400, "Request body must be valid JSON");
		return reply(path == "action/begin" ? begin_action(d, *parsed, header) : finish_action(d, *parsed, header));
	}
	if (path == "passkey/composite-login-begin" || path == "passkey/composite-login-finish" ||
	    path == "passkey/device-proof-begin" || path == "passkey/device-proof-finish" ||
	    path == "passkey/composite-signup-finish") {
		if (!parsed || !parsed->is_object()) throw AppError(400, "Request body must be valid JSON");
		return browser_login(d, *parsed, ctx, path.ends_with("-begin"), path.starts_with("passkey/device-proof-"),
		                     path == "passkey/composite-signup-finish");
	}
	if (path == "passkey/signup-begin" || path == "passkey/signup-finish") {
		if (!parsed) throw AppError(400, "Request body must be valid JSON");
		if (path == "passkey/signup-begin") return reply(signup_begin(d, *parsed, ctx));
		return reply(signup_finish(d, *parsed, ctx), 201);
	}
	auto p = parsed.value_or(Json::object());
	if (path == "passkey/recovery-begin" || path == "passkey/recovery-finish")
		return reply(recovery::handle(d, path == "passkey/recovery-begin", p, ctx));
	if (path == "passkey/register-begin")
		return reply(register_begin(d, actor(d, header), ctx.action_proof));
	if (path == "passkey/register-finish")
		return reply(register_finish(d, actor(d, header), p), 201);
	if (path == "passkey/delete")
		return reply(remove_key(d, actor(d, header), p, ctx.action_proof));
	if (path == "passkey/list")
		return reply(list_keys(d, actor(d, header)));
	if (path == "passkey/login-begin")
		return reply(login_begin(d, p, ctx));
	if (path == "passkey/login-finish") {
		HttpReply result;
		result.body = login_finish(d, p, ctx, nullptr, &result.cookies);
		return result;
	}
	if (path == "passkey/device-link")
		return reply(pairing::create(d, actor(d, header).id));
	if (path == "passkey/device-register-begin")
		return reply(pairing::begin(d, p, ctx));
	if (path == "passkey/device-register-finish")
		return reply(pairing::finish(d, p, ctx), 202);
	for (std::string op : {"status", "approve", "reject"})
		if (path == "passkey/device-pairing-" + op) {
			auto a = actor(d, header);
			return reply(pairing::manage(d, op, a.id, a.token, p, ctx.action_proof));
		}
	if (path == "passkey/recovery-code-status") {
		auto user = actor(d, header).id;
		auto rows = d.db.query("SELECT EXISTS(SELECT 1 FROM user_recovery_codes WHERE "
		                       "user_id=$1 AND revoked_at IS NULL "
		                       "AND used_at IS NULL), (u.created_at>now()-interval '15 minutes' "
		                       "OR EXISTS(SELECT 1 "
		                       "FROM recovery_requests WHERE user_id=$1 AND "
		                       "completed_at>now()-interval '15 minutes')), "
		                       "r.id," +
		                           cmd::iso("r.created_at") + "," + cmd::iso("r.eligible_at") +
		                           ",c.nickname FROM users u LEFT JOIN recovery_requests r ON "
		                           "r.user_id=u.id AND "
		                           "r.cancelled_at IS NULL AND r.completed_at IS NULL LEFT JOIN "
		                           "passkey_candidates c ON "
		                           "c.id=r.candidate_id AND c.user_id=u.id AND "
		                           "c.purpose='recovery' WHERE u.id=$1",
		                       {user});
		if (rows.empty())
			throw AppError(401, "Invalid user access token");
		auto &r = rows.rows.front();
		bool active = r[0] == "t";
		Json pending = nullptr;
		if (r[2])
			pending = Json{
			    {"requestId", *r[2]}, {"createdAt", *r[3]}, {"eligibleAt", *r[4]}, {"device", cmd::nullable(r[5])}};
		return reply(Json{
		    {"hasActiveCode", active}, {"canIssueWithoutProof", !active && r[1] == "t"}, {"pendingRecovery", pending}});
	}
	if (path == "passkey/recovery-request-cancel") {
		auto a = actor(d, header);
		auto id = str(p, "requestId");
		if (p.size() != 1 || !is_input_uuid(id))
			throw AppError(400, "requestId is required");
		consume_action_proof(d.sessions.redis(), ctx.action_proof,
		                     {a.id, http_action_binding(a.token), "recovery_request.cancel", id});
		d.db.transaction([&](io::Database &tx) {
			tx.query("SELECT id FROM users WHERE id=$1 FOR UPDATE", {a.id});
			auto rows = tx.query("UPDATE recovery_requests SET cancelled_at=now() "
			                     "WHERE id=$1 AND user_id=$2 "
			                     "AND cancelled_at IS NULL AND completed_at IS NULL "
			                     "RETURNING candidate_id,recovery_code_id",
			                     {id, a.id});
			if (rows.empty())
				throw AppError(409, "No recovery is pending");
			auto &r = rows.rows.front();
			tx.query("UPDATE passkey_candidates SET revoked_at=now() WHERE "
			         "id=$1 AND user_id=$2 AND purpose='recovery' "
			         "AND promoted_at IS NULL AND revoked_at IS NULL",
			         {r[0], a.id});
			tx.query("UPDATE user_recovery_codes SET revoked_at=now() WHERE "
			         "id=$1 AND user_id=$2 AND used_at IS NULL",
			         {r[1], a.id});
			record_security_event(tx, a.id, "recovery.cancelled", Json::object());
		});
		return reply(Json{{"cancelled", true}});
	}
	auto action = path.substr(8);
	if (action == "recovery-code-issue" || action == "recovery-code-begin" || action == "recovery-code-finish" ||
	    action == "recovery-confirm-begin" || action == "recovery-confirm-finish") {
		if (!parsed || !parsed->is_object())
			throw AppError(400, "Request body must be valid JSON");
		return recovery::self_service(d, action, p, ctx, header);
	}
	if (action == "export")
		return reply(Json{{"error", "passkey action '" + action + "' is not available in this server build"}}, 501);
	return reply(Json{{"error", "Unknown passkey action: " + action}}, 404);
}
} // namespace cr::app

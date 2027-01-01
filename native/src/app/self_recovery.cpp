// Domain: authentication
// @implements SPEC-RECOVERY-RATE-LIMIT
// auth/recovery-code.ts, auth/recovery-request.ts and http/recovery-code-handler.ts
#include "app/command_util.hpp"
#include "app/input_uuid.hpp"
#include "app/pairing.hpp"
#include "app/passkey.hpp"
#include "app/recovery.hpp"
#include "app/security_event.hpp"
#include "app/session_registry.hpp"
#include "core/client_ip.hpp"
#include "core/integer.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"
#include "core/webauthn.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include <algorithm>
#include <array>

namespace cr::app::recovery {
namespace {
using namespace lapilli::crypto;
constexpr int ttl = 300;
std::string field(const Json &v, const char *name) {
	auto it = v.find(name);
	return it != v.end() && it->is_string() ? it->get<std::string>() : "";
}
[[noreturn]] void invalid() { throw AppError(401, "Recovery code is invalid or can no longer be used"); }
const Config::RecoveryKey &key(const Config &config) {
	if (!config.recovery_key)
		throw AppError(501, "Recovery codes are not configured");
	return *config.recovery_key;
}
std::string digest(const Config::RecoveryKey &k, const std::string &id, const std::string &secret) {
	std::string message;
	for (std::string_view part : std::array<std::string_view, 3>{"cernere-recovery-v1", id, secret}) {
		for (int shift = 24; shift >= 0; shift -= 8)
			message.push_back(static_cast<char>((part.size() >> shift) & 255));
		message.append(part);
	}
	return base64url_encode(hmac_sha256(k.key, message));
}
bool canonical(const std::string &v, std::size_t n) {
	auto decoded = base64url_decode(v);
	return decoded && decoded->size() == n && base64url_encode(*decoded) == v;
}
void lock_user(io::Database &tx, const std::string &user) {
	if (tx.query("SELECT id FROM users WHERE id=$1 FOR UPDATE", {user}).empty())
		invalid();
	tx.query("SELECT f.id FROM account_federations f JOIN account_federation_members m ON m.federation_id=f.id "
	         "JOIN users primary_user ON primary_user.id=f.primary_user_id WHERE m.user_id=$1 FOR SHARE OF f,primary_user",
	         {user});
	auto state = current_user_state(tx, user);
	if (state.access_status == "locked" || state.effective_access_status == "locked" || state.own_role == "admin" ||
	    state.role == "admin")
		invalid();
}
bool grace(io::Database &db, const std::string &id) {
	return !db.query("SELECT 1 FROM users u WHERE id=$1 AND (created_at>clock_timestamp()-interval '15 minutes' "
	                 "OR EXISTS(SELECT 1 FROM recovery_requests WHERE user_id=u.id AND "
	                 "completed_at>clock_timestamp()-interval '15 minutes')) AND NOT EXISTS(SELECT 1 FROM "
	                 "user_recovery_codes WHERE user_id=u.id AND used_at IS NULL AND revoked_at IS NULL)",
	                 {id})
	            .empty();
}
void cancel_open(io::Database &tx, const std::string &id) {
	tx.query("WITH cancelled AS (UPDATE recovery_requests SET cancelled_at=now() WHERE user_id=$1 "
	         "AND cancelled_at IS NULL AND completed_at IS NULL RETURNING candidate_id) "
	         "UPDATE passkey_candidates SET revoked_at=now() WHERE user_id=$1 AND purpose='recovery' "
	         "AND id IN (SELECT candidate_id FROM cancelled) AND promoted_at IS NULL AND revoked_at IS NULL",
	         {id});
}
Json issue(AuthDeps &d, const AuthRequestCtx &ctx, const std::string &header) {
	auto bearer = core::jwt::extract_bearer(header);
	if (!bearer)
		throw AppError(401, "Unauthorized: missing bearer token");
	auto claims = verify_user_token(d.db, d.config, *bearer, core::now_ms() / 1000);
	auto user = field(claims, "sub");
	d.sessions.check_rate_limit("recovery-code-issue:" + user, 10, 3600);
	const auto &k = key(d.config);
	bool first = grace(d.db, user);
	if (!first)
		consume_action_proof(d.sessions.redis(), ctx.action_proof,
		                     {user, http_action_binding(*bearer), "recovery_code.issue", user});
	auto id = base64url_encode(random_bytes(16)), secret = base64url_encode(random_bytes(32));
	std::string issued;
	d.db.transaction([&](io::Database &tx) {
		lock_user(tx, user);
		assert_user_session_current(tx, d.config, claims);
		if (first && !grace(tx, user))
			throw AppError(409, "A recovery code already exists; reissue it from your profile");
		cancel_open(tx, user);
		tx.query("UPDATE user_recovery_codes SET revoked_at=now() WHERE user_id=$1 AND used_at IS NULL "
		         "AND revoked_at IS NULL",
		         {user});
		auto result = tx.query("WITH gen AS (UPDATE users SET recovery_generation=recovery_generation+1 WHERE id=$1 "
		                       "RETURNING id,recovery_generation) INSERT INTO "
		                       "user_recovery_codes(id,user_id,secret_digest,key_id,generation) "
		                       "SELECT $2,id,$3,$4,recovery_generation FROM gen RETURNING " +
		                           cmd::iso("created_at"),
		                       {user, id, digest(k, id, secret), k.id});
		issued = *result.rows.at(0)[0];
		if (!first)
			record_security_event(tx, user, "recovery.code_reissued", Json::object());
	});
	return Json{{"code", "CRRC1." + id + "." + secret}, {"issuedAt", issued}};
}
Json begin(AuthDeps &d, const Json &p) {
	const auto &k = key(d.config);
	auto code = field(p, "code");
	if (p.size() != 1 || code.empty() || code.size() > 256)
		invalid();
	auto parts = lapilli::text::split(lapilli::text::js_trim(code), '.');
	if (parts.size() != 3 || parts[0] != "CRRC1" || !canonical(parts[1], 16) || !canonical(parts[2], 32))
		invalid();
	auto &id = parts[1];
	auto rows = d.db.query("SELECT user_id,secret_digest FROM user_recovery_codes WHERE id=$1 AND key_id=$2 "
	                       "AND used_at IS NULL AND revoked_at IS NULL",
	                       {id, k.id});
	if (rows.empty() || !constant_time_equal(*rows.rows[0][1], digest(k, id, parts[2])))
		invalid();
	auto user = *rows.rows[0][0];
	Json record;
	std::string label;
	bool conflict = false;
	d.db.transaction([&](io::Database &tx) {
		lock_user(tx, user);
		auto current = tx.query(
		    "SELECT u.display_name,u.auth_epoch,u.recovery_generation FROM users u JOIN user_recovery_codes c "
		    "ON c.user_id=u.id AND c.generation=u.recovery_generation WHERE u.id=$1 AND c.id=$2 AND c.key_id=$3 "
		    "AND c.used_at IS NULL AND c.revoked_at IS NULL FOR UPDATE OF c",
		    {user, id, k.id});
		if (current.empty())
			invalid();
		auto open = tx.query("SELECT recovery_code_id FROM recovery_requests WHERE user_id=$1 AND completed_at IS NULL "
		                     "AND cancelled_at IS NULL FOR UPDATE",
		                     {user});
		if (!open.empty()) {
			if (open.rows[0][0] != id)
				invalid();
			cancel_open(tx, user);
			tx.query("UPDATE user_recovery_codes SET revoked_at=now() WHERE id=$1", {id});
			record_security_event(tx, user, "recovery.cancelled", Json::object());
			conflict = true;
			return;
		}
		auto &r = current.rows[0];
		label = lapilli::text::js_trim(r[0].value_or(""));
		if (label.empty())
			label = "Cernere " + user.substr(0, 8);
		record = Json{{"userId", user},
		              {"recoveryCodeId", id},
		              {"authEpoch", core::require_integer<std::int64_t>(*r[1])},
		              {"recoveryGeneration", core::require_integer<std::int64_t>(*r[2])}};
	});
	if (conflict)
		throw AppError(409,
		               "This recovery code was used twice, so it has been cancelled for safety. Contact an "
		               "administrator to recover your account.",
		               "recovery_conflict");
	auto options = registration_options(d, user, label);
	auto ceremony = random_uuid();
	Json pending{{"challenge", options.at("challenge")}};
	pending.update(record);
	d.sessions.redis().set_ex("passkey:recovery-code:" + ceremony, pending.dump(), ttl);
	return Json{{"ceremonyId", ceremony}, {"options", options}};
}
Json finish(AuthDeps &d, const Json &p, const AuthRequestCtx &ctx) {
	const auto &k = key(d.config);
	auto id = field(p, "ceremonyId");
	if (!is_input_uuid(id) || !p.contains("response") || !p.at("response").is_object())
		throw AppError(400, "ceremonyId and response are required");
	auto raw = d.sessions.redis().getdel("passkey:recovery-code:" + id);
	if (!raw)
		throw AppError(401, "Recovery expired; scan the QR code again");
	auto v = lapilli::json::try_parse(*raw);
	if (!v || v->size() != 5 || !is_input_uuid(field(*v, "userId")) || !canonical(field(*v, "recoveryCodeId"), 16) ||
	    field(*v, "challenge").empty() || !v->contains("authEpoch") || !v->contains("recoveryGeneration") ||
	    !core::jwt::is_js_safe_integer(v->at("authEpoch")) ||
	    !core::jwt::is_js_safe_integer(v->at("recoveryGeneration")))
		invalid();
	auto user = field(*v, "userId"), code = field(*v, "recoveryCodeId");
	auto &response = p.at("response");
	core::webauthn::Credential cred;
	try {
		cred = core::webauthn::registration(
		    response, {field(*v, "challenge"), d.config.rp_id, d.config.webauthn_origins, {}, false});
	} catch (const core::webauthn::Invalid &) {
		throw AppError(401, "Passkey registration failed verification");
	}
	auto transports = response.at("response").value("transports", Json::array());
	if (!transports.is_array() || !std::ranges::all_of(transports, [](const Json &t) { return t.is_string(); }))
		invalid();
	auto label = pairing::device_label(ctx.user_agent), candidate = random_uuid();
	std::string eligible;
	d.db.transaction([&](io::Database &tx) {
		lock_user(tx, user);
		if (tx.query("SELECT c.id FROM users u JOIN user_recovery_codes c ON c.user_id=u.id AND "
		             "c.generation=u.recovery_generation "
		             "WHERE u.id=$1 AND c.id=$2 AND c.key_id=$3 AND u.auth_epoch=$4 AND u.recovery_generation=$5 "
		             "AND c.used_at IS NULL AND c.revoked_at IS NULL AND NOT EXISTS(SELECT 1 FROM recovery_requests "
		             "WHERE user_id=$1 AND cancelled_at IS NULL AND completed_at IS NULL) FOR UPDATE OF c",
		             {user, code, k.id, v->at("authEpoch").dump(), v->at("recoveryGeneration").dump()})
		        .empty())
			invalid();
		if (!tx.query("SELECT 1 FROM passkeys WHERE credential_id=$1", {cred.id}).empty())
			invalid();
		tx.query(
		    "INSERT INTO passkey_candidates(id,user_id,purpose,credential_id,public_key,counter,device_type,backed_up,"
		    "transports,nickname,aaguid) VALUES($1,$2,'recovery',$3,decode($4,'hex'),$5,$6,$7,$8::jsonb,$9,$10)",
		    {candidate, user, cred.id, to_hex(cred.cose), std::to_string(cred.counter),
		     cred.multi ? "multiDevice" : "singleDevice", cred.backed_up ? "true" : "false", transports.dump(), label,
		     cred.aaguid});
		auto result = tx.query(
		    "INSERT INTO recovery_requests(id,user_id,recovery_code_id,candidate_id,auth_epoch,recovery_generation,"
		    "eligible_at) VALUES($1,$2,$3,$4,$5,$6,now()+interval '24 hours') RETURNING " +
		        cmd::iso("eligible_at"),
		    {random_uuid(), user, code, candidate, v->at("authEpoch").dump(), v->at("recoveryGeneration").dump()});
		eligible = *result.rows.at(0)[0];
		record_security_event(tx, user, "recovery.requested", Json{{"device", label}, {"eligibleAt", eligible}});
	});
	return Json{{"pending", true}, {"eligibleAt", eligible}};
}
Json confirm(AuthDeps &d, const Json &p, const AuthRequestCtx &ctx) {
	auto id = field(p, "confirmId");
	if (!is_input_uuid(id) || !p.contains("response") || !p.at("response").is_object())
		throw AppError(400, "confirmId and response are required");
	auto challenge = d.sessions.redis().getdel("passkey:recovery-confirm:" + id);
	if (!challenge || challenge->empty())
		throw AppError(401, "Challenge expired; try again");
	auto &response = p.at("response");
	auto credential = field(response, "id");
	auto rows =
	    d.db.query("SELECT id,user_id,encode(public_key,'hex'),counter,nickname FROM passkey_candidates "
	               "WHERE credential_id=$1 AND purpose='recovery' AND revoked_at IS NULL AND promoted_at IS NULL",
	               {credential});
	auto missing = AppError(401, "No pending recovery for this passkey");
	if (rows.size() != 1)
		throw missing;
	const auto &r = rows.rows.front();
	auto user = *r[1];
	auto cose = from_hex(*r[2]);
	if (!cose)
		throw missing;
	std::uint32_t count;
	try {
		count = core::webauthn::assertion(response, {*challenge, d.config.rp_id, d.config.webauthn_origins, {}, false},
		                                  *cose, core::require_integer<std::int64_t>(*r[3]));
	} catch (const core::webauthn::Invalid &) {
		throw AppError(401, "Passkey signature failed");
	}
	auto verified = core::now_ms();
	Json out;
	d.db.transaction([&](io::Database &tx) {
		lock_user(tx, user);
		auto req =
		    tx.query("SELECT id,frozen_at,eligible_at>clock_timestamp()," + cmd::iso("eligible_at") +
		                 ",auth_epoch,recovery_generation,recovery_code_id FROM recovery_requests WHERE "
		                 "candidate_id=$1 AND user_id=$2 AND completed_at IS NULL AND cancelled_at IS NULL FOR UPDATE",
		             {r[0], user});
		if (req.size() != 1)
			throw missing;
		auto &q = req.rows.front();
		if (q[1])
			throw AppError(403, "This recovery is on hold; contact an administrator");
		if (q[2] != "f")
			throw AppError(409, "Recovery completes after " + *q[3], "recovery_waiting");
		if (tx.query(
		          "UPDATE user_recovery_codes c SET used_at=now() FROM users u WHERE c.id=$1 AND c.user_id=$2 "
		          "AND u.id=c.user_id AND c.generation=$3 AND u.recovery_generation=c.generation AND u.auth_epoch=$4 "
		          "AND c.key_id=$5 AND c.used_at IS NULL AND c.revoked_at IS NULL RETURNING c.id",
		          {q[6], user, q[5], q[4], key(d.config).id})
		        .empty())
			throw AppError(401, "Recovery authorization changed; start again");
		tx.query("UPDATE passkeys SET revoked_at=now() WHERE user_id=$1 AND revoked_at IS NULL", {user});
		auto promotion =
		    tx.query("WITH candidate AS (UPDATE passkey_candidates SET promoted_at=now() WHERE id=$1 AND user_id=$2 "
		             "AND credential_id=$3 AND public_key=decode($4,'hex') AND counter=$5 AND purpose='recovery' "
		             "AND promoted_at IS NULL AND revoked_at IS NULL RETURNING *) "
		             "INSERT INTO "
		             "passkeys(id,user_id,credential_id,public_key,counter,device_type,backed_up,transports,nickname,"
		             "aaguid,discoverable,last_used_at) SELECT "
		             "gen_random_uuid(),user_id,credential_id,public_key,$6,device_type,"
		             "backed_up,transports,nickname,aaguid,true,now() FROM candidate RETURNING id",
		             {r[0], user, credential, r[2], r[3], std::to_string(count)});
		if (promotion.empty())
			throw missing;
		tx.query("UPDATE device_credentials SET revoked_at=now(),revoked_reason='recovery' WHERE user_id=$1 AND "
		         "revoked_at IS NULL",
		         {user});
		tx.query("DELETE FROM refresh_sessions WHERE user_id=$1", {user});
		tx.query("UPDATE recovery_requests SET completed_at=now() WHERE id=$1", {q[0]});
		auto updated =
		    tx.query("UPDATE users SET auth_epoch=auth_epoch+1,mfa_revision=mfa_revision+1,"
		             "recovery_generation=recovery_generation+1,last_login_at=now(),updated_at=now() WHERE id=$1 "
		             "RETURNING login,nullif(display_name,''),display_name_source,role,mfa_revision,auth_epoch",
		             {user});
		auto &u = updated.rows.at(0);
		Json detail = Json::object();
		if (r[4])
			detail["device"] = *r[4];
		record_security_event(tx, user, "recovery.completed", detail, ctx.device_ip);
		Json auth{{"authTime", verified / 1000},
		          {"authTimeMs", verified},
		          {"revision", core::require_integer<std::int64_t>(*u[4])},
		          {"amr", Json::array({"pop", "mfa"})}};
		auto pair = generate_token_pair(tx, d.config, user, *u[3], auth, core::require_integer<std::int64_t>(*u[5]), std::nullopt);
		tx.query("INSERT INTO refresh_sessions(id,user_id,auth_epoch,authentication,refresh_token,expires_at) "
		         "VALUES($1,$2,$3,$4::jsonb,$5,now()+interval '30 days')",
		         {random_uuid(), user, u[5], auth.dump(), hash_refresh_token(pair.refresh_token)});
		Json account{{"id", user},
		             {"login", cmd::nullable(u[0])},
		             {"displayName", cmd::nullable(u[1])},
		             {"role", pair.role},
		             {"needsProfile", u[2] == "unset"}};
		out = Json{{"recovered", true},
		           {"user", account},
		           {"accessToken", pair.access_token},
		           {"refreshToken", pair.refresh_token}};
	});
	if (d.registry)
		d.registry->close_user(user, "Account recovered");
	return out;
}
} // namespace

HttpReply self_service(AuthDeps &d, const std::string &action, const Json &p, const AuthRequestCtx &ctx,
                       const std::string &header) {
	if (action == "recovery-code-issue")
		return {201, issue(d, ctx, header), {}, {}};
	key(d.config);
	d.sessions.check_rate_limit(action + ":ip:" + core::rate_limit_subject(ctx.ip), 15, 60);
	d.sessions.check_rate_limit(action + ":wide:" + core::wide_rate_limit_subject(ctx.ip), 600, 60);
	d.sessions.check_rate_limit(action + ":global", 6000, 60);
	if (action == "recovery-code-begin")
		return {200, begin(d, p), {}, {}};
	if (action == "recovery-code-finish")
		return {202, finish(d, p, ctx), {}, {}};
	if (action == "recovery-confirm-begin") {
		auto options = confirmation_options(d.config);
		auto id = random_uuid();
		d.sessions.redis().set_ex("passkey:recovery-confirm:" + id, field(options, "challenge"), ttl);
		return {200, Json{{"confirmId", id}, {"options", options}}, {}, {}};
	}
	if (action == "recovery-confirm-finish")
		return {200, confirm(d, p, ctx), {}, {}};
	throw AppError(404, "Unknown recovery action");
}
} // namespace cr::app::recovery

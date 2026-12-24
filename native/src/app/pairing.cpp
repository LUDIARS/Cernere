// Domain: authentication
// @implements SPEC-DEVICE-PAIRING
// auth/device-pairing.ts and auth/passkey-candidate.ts
#include "app/pairing.hpp"
#include "app/input_uuid.hpp"
#include "app/mfa.hpp"
#include "app/passkey.hpp"
#include "app/security_event.hpp"
#include "core/client_ip.hpp"
#include "core/integer.hpp"
#include "core/time.hpp"
#include "core/webauthn.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"
#include <algorithm>

namespace cr::app::pairing {
namespace {
using namespace lapilli::crypto;
std::string str(const Json &p, const char *k) {
	auto i = p.find(k);
	return i != p.end() && i->is_string() ? i->get<std::string>() : "";
}
std::string digest(const std::string &token) { return base64url_encode(sha256_raw(token)); }
std::string ceremony(const std::string &id) { return "passkey:pairing-ceremony:" + id; }
[[noreturn]] void expired() { throw AppError(401, "Pairing expired; scan a new QR code"); }
[[noreturn]] void conflict() { throw AppError(409, "This device can no longer be approved; start again"); }
void revoke(io::Database &tx, const std::string &id) {
	tx.query("UPDATE passkey_candidates SET revoked_at=now() WHERE id=(SELECT candidate_id FROM device_pairings WHERE "
	         "id=$1) AND promoted_at IS NULL AND revoked_at IS NULL",
	         {id});
	tx.query("UPDATE device_pairings SET rejected_at=now() WHERE id=$1", {id});
}
} // namespace
Json create(AuthDeps &d, const std::string &user) {
	d.sessions.check_rate_limit("passkey-pairing-create:" + user, 10, 600);
	auto base = lapilli::url::parse(d.config.frontend_url);
	if (!base || (base->protocol != "https:" && base->protocol != "http:"))
		throw AppError(503, "Pairing is unavailable");
	auto token = base64url_encode(random_bytes(32)), id = random_uuid();
	d.db.transaction([&](io::Database &tx) {
		auto row = tx.query("SELECT auth_epoch FROM users WHERE id=$1 FOR UPDATE", {user});
		if (row.empty())
			throw AppError(401, "User not found");
		tx.query("UPDATE device_pairings SET revoked_at=now() WHERE user_id=$1 AND claimed_at IS NULL AND revoked_at "
		         "IS NULL",
		         {user});
		tx.query("INSERT INTO device_pairings(id,user_id,token_digest,auth_epoch,expires_at) "
		         "VALUES($1,$2,$3,$4,now()+interval '180 seconds')",
		         {id, user, digest(token), row.rows[0][0]});
	});
	return Json{{"pairingId", id}, {"url", base->origin() + "/device-register#t=" + token}, {"expiresIn", 180}};
}
Json begin(AuthDeps &d, const Json &p, const AuthRequestCtx &ctx) {
	d.sessions.check_rate_limit("passkey-pairing-begin:" + core::rate_limit_subject(ctx.ip), 60, 600);
	auto token = str(p, "token");
	auto invalid = AppError(401, "Pairing link is invalid or expired");
	if (token.empty() || token.size() > 512)
		throw invalid;
	auto row = d.db.query("UPDATE device_pairings p SET claimed_at=now() FROM users u WHERE p.user_id=u.id AND "
	                      "p.token_digest=$1 AND p.revoked_at IS NULL AND p.claimed_at IS NULL RETURNING "
	                      "p.id,u.id,u.display_name,p.expires_at>now() AND u.auth_epoch=p.auth_epoch",
	                      {digest(token)});
	if (row.empty() || row.rows[0][3] != "t")
		throw invalid;
	auto &r = row.rows[0];
	auto user = *r[1], label = lapilli::text::js_trim(r[2].value_or(""));
	if (label.empty())
		label = "Cernere " + user.substr(0, 8);
	auto opts = options(d, user, label);
	auto id = random_uuid();
	Json value = {{"challenge", opts.at("challenge")}, {"pairingId", *r[0]}, {"userId", user}};
	d.sessions.redis().set_ex(ceremony(id), value.dump(), 300);
	return Json{{"ceremonyId", id}, {"options", opts}, {"account", Json{{"label", label}}}};
}
Json finish(AuthDeps &d, const Json &p, const AuthRequestCtx &ctx) {
	auto id = str(p, "ceremonyId");
	if (id.empty() || !p.contains("response") || !p.at("response").is_object())
		throw AppError(400, "ceremonyId and response are required");
	if (!is_uuid(id))
		expired();
	auto raw = d.sessions.redis().getdel(ceremony(id));
	if (!raw)
		expired();
	auto record = lapilli::json::parse(*raw);
	auto user = str(record, "userId"), pair = str(record, "pairingId"), challenge = str(record, "challenge");
	if (!is_uuid(user) || !is_uuid(pair) || challenge.empty())
		expired();
	auto &response = p.at("response");
	core::webauthn::Credential cred;
	try {
		cred =
		    core::webauthn::registration(response, {challenge, d.config.rp_id, d.config.webauthn_origins, {}, false});
	} catch (const core::webauthn::Invalid &) {
		throw AppError(400, "Passkey registration failed verification");
	}
	auto transports = response.at("response").value("transports", Json::array());
	if (!transports.is_array() || !std::ranges::all_of(transports, [](const Json &v) { return v.is_string(); }))
		throw AppError(400, "Invalid passkey transports");
	auto label = device_label(ctx.user_agent);
	auto name =
	    lapilli::text::to_utf8(lapilli::text::to_utf16(lapilli::text::js_trim(str(p, "nickname"))).substr(0, 64));
	auto code = verification_code().substr(0, 4), candidate = random_uuid();
	d.db.transaction([&](io::Database &tx) {
		auto u = tx.query("SELECT auth_epoch FROM users WHERE id=$1 FOR UPDATE", {user});
		if (u.empty() || tx.query("SELECT id FROM device_pairings WHERE id=$1 AND user_id=$2 AND auth_epoch=$3 AND "
		                          "claimed_at>clock_timestamp()-interval '600 seconds' AND candidate_id IS NULL AND "
		                          "rejected_at IS NULL AND revoked_at IS NULL AND approved_at IS NULL FOR UPDATE",
		                          {pair, user, u.rows[0][0]})
		                     .empty())
			expired();
		tx.query("INSERT INTO "
		         "passkey_candidates(id,user_id,purpose,credential_id,public_key,counter,device_type,backed_up,"
		         "transports,nickname,aaguid) VALUES($1,$2,'pairing',$3,decode($4,'hex'),$5,$6,$7,$8::jsonb,$9,$10)",
		         {candidate, user, cred.id, to_hex(cred.cose), std::to_string(cred.counter),
		          cred.multi ? "multiDevice" : "singleDevice", cred.backed_up ? "true" : "false", transports.dump(),
		          name.empty() ? label : name, cred.aaguid});
		tx.query("UPDATE device_pairings SET candidate_id=$2,match_code=$3,candidate_label=$4 WHERE id=$1",
		         {pair, candidate, code, label});
		record_security_event(tx, user, "passkey.pairing_requested", Json{{"device", label}});
	});
	return Json{{"pending", true}, {"pairingId", pair}, {"matchCode", code}};
}
Json manage(AuthDeps &d, const std::string &op, const std::string &user, const std::string &token, const Json &p,
            const std::string &proof) {
	auto pair = str(p, "pairingId"), code = str(p, "matchCode");
	bool approve = op == "approve";
	if (!is_input_uuid(pair) || p.size() != (approve ? 2u : 1u) ||
	    (approve && (code.size() != 4 || code.find_first_not_of("0123456789") != code.npos)))
		throw AppError(400, approve ? "pairingId and the 4-digit number shown on the other device are required"
		                            : "pairingId is required");
	if (op == "reject") {
		d.db.transaction([&](io::Database &tx) {
			if (!tx.query(
			           "SELECT id FROM device_pairings WHERE id=$1 AND user_id=$2 AND approved_at IS NULL FOR UPDATE",
			           {pair, user})
			         .empty())
				revoke(tx, pair);
		});
		return Json{{"rejected", true}};
	}
	auto rows = d.db.query(
	    "SELECT candidate_id,candidate_label,CASE WHEN approved_at IS NOT NULL THEN 'approved' WHEN rejected_at IS NOT "
	    "NULL THEN 'rejected' WHEN revoked_at IS NOT NULL THEN 'expired' WHEN candidate_id IS NOT NULL THEN CASE WHEN "
	    "claimed_at>now()-interval '600 seconds' THEN 'candidate' ELSE 'expired' END WHEN claimed_at IS NOT NULL OR "
	    "expires_at>now() THEN 'waiting' ELSE 'expired' END FROM device_pairings WHERE id=$1 AND user_id=$2",
	    {pair, user});
	if (!approve) {
		if (rows.empty())
			throw AppError(404, "Pairing not found");
		auto &r = rows.rows[0];
		Json out = {{"pairingId", pair}, {"state", *r[2]}};
		if (r[2] == "candidate") {
			if (r[1])
				out["candidateLabel"] = *r[1];
			out["approvalResource"] = pair + ":" + *r[0];
		}
		return out;
	}
	if (rows.empty() || !rows.rows[0][0])
		throw AppError(409, "No device is waiting for approval");
	auto candidate = *rows.rows[0][0];
	auto claims = verify_user_token(d.db, d.config, token, core::now_ms() / 1000);
	consume_action_proof(d.sessions.redis(), proof,
	                     {user, http_action_binding(token), "passkey.pairing_approve", pair + ":" + candidate});
	int attempts = 0;
	d.db.transaction([&](io::Database &tx) {
		if (tx.query("SELECT id FROM users WHERE id=$1 AND auth_epoch=$2 FOR UPDATE",
		             {user, std::to_string(claims.value("authEpoch", std::int64_t{0}))})
		        .empty())
			conflict();
		auto locked = tx.query("SELECT match_code,match_attempts,candidate_label FROM device_pairings WHERE id=$1 AND "
		                       "user_id=$2 AND candidate_id=$3 AND auth_epoch=(SELECT auth_epoch FROM users WHERE "
		                       "id=$2) AND claimed_at>clock_timestamp()-interval '600 seconds' AND revoked_at IS NULL "
		                       "AND rejected_at IS NULL AND approved_at IS NULL FOR UPDATE",
		                       {pair, user, candidate});
		if (locked.empty())
			conflict();
		auto &r = locked.rows[0];
		if (!r[0] || !constant_time_equal(*r[0], code)) {
			attempts = core::require_integer<int>(*r[1]) + 1;
			tx.query("UPDATE device_pairings SET match_attempts=match_attempts+1 WHERE id=$1", {pair});
			if (attempts >= 3)
				revoke(tx, pair);
			return;
		}
		if (tx.query("WITH candidate AS (UPDATE passkey_candidates SET promoted_at=now() WHERE id=$1 AND user_id=$2 "
		             "AND purpose='pairing' AND revoked_at IS NULL AND promoted_at IS NULL RETURNING *) INSERT INTO "
		             "passkeys(id,user_id,credential_id,public_key,counter,device_type,backed_up,transports,nickname,"
		             "aaguid,discoverable) SELECT "
		             "gen_random_uuid(),user_id,credential_id,public_key,counter,device_type,backed_up,transports,"
		             "nickname,aaguid,true FROM candidate RETURNING id",
		             {candidate, user})
		        .empty())
			conflict();
		tx.query("UPDATE device_pairings SET approved_at=now() WHERE id=$1", {pair});
		Json detail = Json::object();
		if (r[2])
			detail["device"] = *r[2];
		record_security_event(tx, user, "passkey.added", detail);
	});
	if (attempts >= 3)
		throw AppError(409, "The number did not match too many times; start again", "pairing_match_locked");
	if (attempts)
		throw AppError(400, "The number does not match the one on the other device", "pairing_match_mismatch");
	return Json{{"approved", true}};
}
} // namespace cr::app::pairing

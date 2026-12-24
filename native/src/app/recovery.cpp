// Domain: authentication
// @implements SPEC-DEVICE-RECOVERY
// Operator-issued recovery grants only (auth/registration-grant.ts).
#include "app/recovery.hpp"
#include "app/command_util.hpp"
#include "app/input_uuid.hpp"
#include "app/pairing.hpp"
#include "app/security_event.hpp"
#include "app/session_registry.hpp"
#include "core/client_ip.hpp"
#include "core/integer.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"
#include "core/webauthn.hpp"
#include "lapilli/crypto.hpp"
#include <algorithm>
#include <set>
namespace cr::app::recovery {
namespace {
using namespace lapilli::crypto;
std::string text(const Json &p, const char *key) {
	auto i = p.find(key);
	return i != p.end() && i->is_string() ? i->get<std::string>() : "";
}
bool ids_ok(const Json &ids) {
	return ids.is_array() && ids.size() <= 100 && std::ranges::all_of(ids, [](const Json &v) {
		       return v.is_string() && is_input_uuid(v.get_ref<const std::string &>());
	       });
}
void selection(bool ok) {
	if (!ok)
		throw AppError(400, "Invalid recovery selection");
}
void lock_users(io::Database &tx, const std::string &user, const std::string &actor) {
	tx.query("SELECT id FROM users WHERE id IN ($1,$2) ORDER BY id FOR UPDATE", {user, actor});
}
Json issue(CommandContext &ctx, const Json &p) {
	auto user = text(p, "userId");
	selection(is_input_uuid(user) && p.size() == (p.contains("revokePasskeyIds") ? 3u : 2u) &&
	          p.contains("revokeAllExistingPasskeys") && p.at("revokeAllExistingPasskeys").is_boolean());
	auto ids = p.value("revokePasskeyIds", Json::array());
	selection(ids_ok(ids));
	bool all = p.at("revokeAllExistingPasskeys").get<bool>();
	if (all != ids.empty())
		throw AppError(400, "Select either all passkeys or specific passkeys");
	Json scope = Json::array();
	for (auto &v : ids)
		if (std::find(scope.begin(), scope.end(), v) == scope.end())
			scope.push_back(v);
	auto token = base64url_encode(random_bytes(32)), id = random_uuid(),
	     expires = core::to_iso8601(core::now_ms() + 900000);
	ctx.db.transaction([&](io::Database &tx) {
		lock_users(tx, user, ctx.user_id);
		auto row =
		    tx.query("SELECT u.auth_epoch,a.auth_epoch,a.mfa_revision FROM users u,users a WHERE u.id=$1 AND a.id=$2",
		             {user, ctx.user_id});
		if (row.empty() || !is_effective_admin(tx, ctx.user_id))
			throw AppError(403, "An active administrator and existing target user are required");
		auto &r = row.rows[0];
		if (!all) {
			auto active = tx.query("SELECT id FROM passkeys WHERE user_id=$1 AND revoked_at IS NULL", {user});
			std::set<std::string> live;
			for (auto &key : active.rows)
				live.insert(*key[0]);
			for (auto &v : scope)
				if (!live.contains(v.get<std::string>()))
					throw AppError(400, "Recovery scope contains an unavailable passkey");
		}
		tx.query("INSERT INTO "
		         "registration_grants(id,purpose,subject_user_id,created_by_user_id,revoke_passkey_ids,revoke_all_"
		         "existing_passkeys,token_hash,expires_at,target_auth_epoch,issuer_auth_epoch,issuer_mfa_revision) "
		         "VALUES($1,'recover_user',$2,$3,$4::jsonb,$5,$6,$7,$8,$9,$10)",
		         {id, user, ctx.user_id, scope.dump(), all ? "true" : "false", sha256_hex(token), expires, r[0], r[1],
		          r[2]});
	});
	return Json{{"grantId", id}, {"token", token}, {"expiresAt", expires}};
}
Json stop(CommandContext &ctx, const Json &p, bool freeze) {
	auto id = text(p, freeze ? "userId" : "grantId");
	selection(is_input_uuid(id) && p.size() == 1);
	bool changed = false;
	ctx.db.transaction([&](io::Database &tx) {
		if (!is_effective_admin(tx, ctx.user_id))
			throw AppError(403, "Administrator required");
		if (freeze) {
			tx.query("SELECT id FROM users WHERE id=$1 FOR UPDATE", {id});
			changed = !tx.query("UPDATE recovery_requests SET frozen_at=now() WHERE user_id=$1 AND cancelled_at IS "
			                    "NULL AND completed_at IS NULL AND frozen_at IS NULL RETURNING id",
			                    {id})
			               .empty();
		} else {
			tx.query("SELECT id FROM users WHERE id=(SELECT subject_user_id FROM registration_grants WHERE id=$1 AND "
			         "purpose='recover_user') FOR UPDATE",
			         {id});
			changed = !tx.query("UPDATE registration_grants SET revoked_at=now() WHERE id=$1 AND "
			                    "purpose='recover_user' AND used_at IS NULL AND revoked_at IS NULL RETURNING id",
			                    {id})
			               .empty();
		}
	});
	return Json{{freeze ? "frozen" : "revoked", changed}};
}
struct Grant {
	std::string id, user, issuer;
	std::int64_t expires;
	Json scope;
	bool all;
};
Grant grant(io::Database &db, const std::string &hash, bool lock = false) {
	auto rows = db.query(
	    std::string(
	        "SELECT id,subject_user_id,created_by_user_id,floor(extract(epoch FROM "
	        "expires_at)*1000)::bigint,revoke_passkey_ids,revoke_all_existing_passkeys FROM registration_grants WHERE "
	        "token_hash=$1 AND purpose='recover_user' AND subject_user_id IS NOT NULL AND created_by_user_id IS NOT "
	        "NULL AND used_at IS NULL AND revoked_at IS NULL AND expires_at>clock_timestamp() AND target_auth_epoch IS "
	        "NOT NULL AND issuer_auth_epoch IS NOT NULL AND issuer_mfa_revision IS NOT NULL") +
	        (lock ? " FOR UPDATE" : ""),
	    {hash});
	if (rows.empty())
		throw AppError(401, "Invalid or expired recovery token");
	auto &r = rows.rows[0];
	return {*r[0], *r[1], *r[2], core::require_integer<std::int64_t>(*r[3]), cmd::parse_jsonb(r[4]), r[5] == "t"};
}
void complete(AuthDeps &d, const Json &pending, const core::webauthn::Credential &cred, const Json &transports) {
	auto hash = text(pending, "grantHash");
	auto initial = grant(d.db, hash);
	d.db.transaction([&](io::Database &tx) {
		lock_users(tx, initial.user, initial.issuer);
		auto g = grant(tx, hash, true);
		if (g.user != initial.user || g.issuer != initial.issuer || g.user != text(pending, "userId") ||
		    !is_effective_admin(tx, g.issuer) ||
		    tx.query("SELECT 1 FROM registration_grants g JOIN users u ON g.subject_user_id=u.id JOIN users a ON "
		             "g.created_by_user_id=a.id WHERE g.id=$1 AND u.auth_epoch=g.target_auth_epoch AND "
		             "a.auth_epoch=g.issuer_auth_epoch AND a.mfa_revision=g.issuer_mfa_revision",
		             {g.id})
		        .empty())
			throw AppError(401, "Recovery authorization changed");
		if (!ids_ok(g.scope) || g.all != g.scope.empty())
			throw AppError(401, "Invalid recovery scope");
		if (pending.at("expiresAt") <= core::now_ms())
			throw AppError(401, "Recovery ceremony expired");
		if (!tx.query("SELECT 1 FROM passkeys WHERE credential_id=$1", {cred.id}).empty())
			throw AppError(400, "This passkey is already registered. Use a different authenticator.");
		tx.query("UPDATE passkeys SET revoked_at=now() WHERE user_id=$1 AND revoked_at IS NULL AND ($2::boolean OR "
		         "$3::jsonb ? id::text)",
		         {g.user, g.all ? "true" : "false", g.scope.dump()});
		tx.query("INSERT INTO "
		         "passkeys(id,user_id,credential_id,public_key,counter,device_type,backed_up,transports,aaguid,"
		         "discoverable) VALUES(gen_random_uuid(),$1,$2,decode($3,'hex'),$4,$5,$6,$7::jsonb,$8,true)",
		         {g.user, cred.id, to_hex(cred.cose), std::to_string(cred.counter),
		          cred.multi ? "multiDevice" : "singleDevice", cred.backed_up ? "true" : "false", transports.dump(),
		          cred.aaguid});
		tx.query("UPDATE device_credentials SET revoked_at=now(),revoked_reason='recovery' WHERE user_id=$1 AND "
		         "revoked_at IS NULL",
		         {g.user});
		tx.query("DELETE FROM refresh_sessions WHERE user_id=$1", {g.user});
		tx.query(
		    "UPDATE users SET "
		    "auth_epoch=auth_epoch+1,mfa_revision=mfa_revision+1,recovery_generation=recovery_generation+1 WHERE id=$1",
		    {g.user});
		tx.query("UPDATE registration_grants SET used_at=now() WHERE id=$1", {g.id});
		tx.query("UPDATE user_recovery_codes SET revoked_at=now() WHERE user_id=$1 AND revoked_at IS NULL AND used_at "
		         "IS NULL",
		         {g.user});
		tx.query(
		    "WITH cancelled AS (UPDATE recovery_requests SET cancelled_at=now() WHERE user_id=$1 AND cancelled_at IS "
		    "NULL AND completed_at IS NULL RETURNING candidate_id) UPDATE passkey_candidates SET revoked_at=now() "
		    "WHERE id IN (SELECT candidate_id FROM cancelled) AND promoted_at IS NULL AND revoked_at IS NULL",
		    {g.user});
		record_security_event(tx, g.user, "recovery.operator", Json::object());
	});
	if (d.registry)
		d.registry->close_user(initial.user, "Account recovered");
}
} // namespace
void register_commands(Dispatcher &d) {
	d.declare_module("account_recovery", "Unknown recovery action", false);
	d.add("account_recovery", "issue", issue);
	d.add("account_recovery", "revoke", [](CommandContext &c, const Json &p) { return stop(c, p, false); });
	d.add("account_recovery", "freeze", [](CommandContext &c, const Json &p) { return stop(c, p, true); });
}
Json handle(AuthDeps &d, bool begin, const Json &p, const AuthRequestCtx &ctx) {
	d.sessions.check_rate_limit("passkey-recovery:" + core::rate_limit_subject(ctx.ip), 15, 60);
	auto token = text(p, "token"), id = text(p, "ceremonyId");
	if (token.size() != 43 ||
	    token.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != token.npos ||
	    (p.contains("ceremonyId") && !is_input_uuid(id)) ||
	    p.size() != 1u + p.count("ceremonyId") + p.count("response"))
		throw AppError(400, "Invalid recovery request");
	auto hash = sha256_hex(token);
	if (begin) {
		auto g = grant(d.db, hash);
		auto opts = pairing::options(d, g.user, "Recovered account");
		opts["excludeCredentials"] = Json::array();
		opts.at("pubKeyCredParams").erase(0);
		auto expires = std::min(g.expires, core::now_ms() + 300000);
		auto seconds = (expires - core::now_ms()) / 1000;
		if (seconds <= 0)
			throw AppError(401, "Recovery grant expired");
		id = random_uuid();
		Json pending = {
		    {"userId", g.user}, {"grantHash", hash}, {"challenge", opts.at("challenge")}, {"expiresAt", expires}};
		d.sessions.redis().set_ex("recovery-ceremony:" + id, pending.dump(), seconds);
		return Json{{"ceremonyId", id}, {"options", opts}};
	}
	if (id.empty() || !p.contains("response") || !p.at("response").is_object())
		throw AppError(400, "Recovery ceremony required");
	auto raw = d.sessions.redis().getdel("recovery-ceremony:" + id);
	auto pending = raw ? lapilli::json::try_parse(*raw) : std::nullopt;
	if (!pending || pending->size() != 4 || !is_input_uuid(text(*pending, "userId")) ||
	    text(*pending, "challenge").empty() || text(*pending, "grantHash") != hash || !pending->contains("expiresAt") ||
	    !core::jwt::is_js_safe_integer(pending->at("expiresAt")) || pending->at("expiresAt") <= core::now_ms())
		throw AppError(401, "Recovery ceremony expired or invalid");
	auto &response = p.at("response");
	core::webauthn::Credential cred;
	try {
		cred = core::webauthn::registration(
		    response, {text(*pending, "challenge"), d.config.rp_id, d.config.webauthn_origins, {}, false, false});
	} catch (const core::webauthn::Invalid &) {
		throw AppError(400, "Passkey registration failed verification");
	}
	auto transports = response.at("response").value("transports", Json::array());
	if (!transports.is_array() || !std::ranges::all_of(transports, [](const Json &t) { return t.is_string(); }))
		throw AppError(400, "Invalid passkey transports");
	complete(d, *pending, cred, transports);
	return Json{{"recovered", true}};
}
} // namespace cr::app::recovery

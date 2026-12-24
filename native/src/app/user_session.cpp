// Domain: authentication
// @implements SPEC-DEVICE-REVOCATION
// @spec トークン用途・既定値・共通プロフィールの境界 / トークン用途の分離
#include "app/user_session.hpp"

#include "core/integer.hpp"
#include "core/jwt.hpp"
#include <algorithm>

namespace cr::app {

namespace {

std::int64_t to_int(const io::PgValue& v) { return v ? core::require_integer<std::int64_t>(*v) : 0; }

std::string parse_access_status(const io::PgValue& v) {
	if (v && (*v == "pending" || *v == "active")) return *v;
	return "locked";
}

} // namespace

bool is_uuid(std::string_view s) {
	if (s.size() != 36) return false;
	for (std::size_t i = 0; i < s.size(); ++i) {
		const char c = s[i];
		if (i == 8 || i == 13 || i == 18 || i == 23) {
			if (c != '-') return false;
		} else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
			return false;
		}
	}
	return true;
}

CurrentUserState current_user_state(io::Database& db, const std::string& user_id) {
	// Cernere が署名した sub は常に UUID。形が違えば Postgres の 22P02 (基盤障害に見える) を待たずに失効扱い。
	if (!is_uuid(user_id)) throw Revoked("User session is no longer valid");
	// users + 連携 (account_federation_members → account_federations → 主の users) を 1 往復で読む。
	const auto rows = db.query(
	    "SELECT u.id::text AS sub, u.role, u.auth_epoch::text AS auth_epoch, u.mfa_revision::text AS mfa_revision, "
	    "u.access_status, f.subject_id::text AS subject_id, f.primary_user_id::text AS primary_user_id, "
	    "p.role AS primary_role, p.access_status AS primary_access_status "
	    "FROM users u "
	    "LEFT JOIN account_federation_members m ON m.user_id = u.id "
	    "LEFT JOIN account_federations f ON f.id = m.federation_id "
	    "LEFT JOIN users p ON p.id = f.primary_user_id "
	    "WHERE u.id = $1 LIMIT 1",
	    {user_id});
	if (rows.empty()) throw Revoked("User session is no longer valid");
	CurrentUserState s;
	s.sub = rows.at(0, "sub").value_or("");
	s.own_role = rows.at(0, "role").value_or("general");
	s.auth_epoch = to_int(rows.at(0, "auth_epoch"));
	s.mfa_revision = to_int(rows.at(0, "mfa_revision"));
	s.access_status = parse_access_status(rows.at(0, "access_status"));
	if (s.access_status == "locked") throw Revoked("This account is locked");
	s.federation_subject = rows.at(0, "subject_id");
	const auto primary = rows.at(0, "primary_user_id");
	// pickEffectiveRole: 主が別のアカウントで、主の role が読めて主が active のときだけ主の role。
	s.role = s.own_role;
	s.effective_access_status = s.access_status;
	if (primary && *primary != s.sub) {
		const auto primary_role = rows.at(0, "primary_role");
		const auto primary_access = rows.at(0, "primary_access_status");
		if (primary_role && primary_access == std::optional<std::string>("active")) s.role = *primary_role;
		// effectiveAccessStatus: 自分が locked でなければ主の状態 (主の行が無ければ locked)。
		s.effective_access_status = parse_access_status(primary_access);
	}
	return s;
}

std::optional<EffectiveRole> load_effective_role(io::Database& db, const std::string& user_id) {
	if (!is_uuid(user_id)) return std::nullopt;
	const auto rows = db.query(
	    "SELECT u.id::text AS sub, u.role, u.access_status, f.primary_user_id::text AS primary_user_id, "
	    "p.role AS primary_role, p.access_status AS primary_access_status "
	    "FROM users u "
	    "LEFT JOIN account_federation_members m ON m.user_id = u.id "
	    "LEFT JOIN account_federations f ON f.id = m.federation_id "
	    "LEFT JOIN users p ON p.id = f.primary_user_id "
	    "WHERE u.id = $1 LIMIT 1",
	    {user_id});
	if (rows.empty()) return std::nullopt;
	EffectiveRole r;
	r.role = rows.at(0, "role").value_or("general");
	r.own_access_status = parse_access_status(rows.at(0, "access_status"));
	const auto primary = rows.at(0, "primary_user_id");
	if (primary && *primary != rows.at(0, "sub").value_or("")) {
		const auto primary_role = rows.at(0, "primary_role");
		if (primary_role && rows.at(0, "primary_access_status") == std::optional<std::string>("active")) r.role = *primary_role;
	}
	return r;
}

bool is_effective_admin(io::Database& db, const std::string& user_id) {
	const auto r = load_effective_role(db, user_id);
	return r && r->role == "admin";
}

void assert_user_session_current(io::Database& db, const Config& config, const Json& claims,
                                 const std::string& service_project) {
	const auto user = current_user_state(db, claims.at("sub").get<std::string>());
	const auto num = [&](const char* key) -> std::optional<std::int64_t> {
		const auto it = claims.find(key);
		if (it == claims.end() || it->is_null()) return std::nullopt;
		return static_cast<std::int64_t>(lapilli::json::js_number_value(*it));
	};
	if (num("authEpoch").value_or(0) != user.auth_epoch || claims.at("role").get<std::string>() != user.role) {
		throw Revoked("User session was revoked");
	}
	if (const auto mfa = num("mfaRevision"); mfa && *mfa != user.mfa_revision) throw Revoked("User session was revoked");
	if (const auto auth = claims.find("authentication"); auth != claims.end() && !auth->is_null()) {
		if (static_cast<std::int64_t>(lapilli::json::js_number_value(auth->at("revision"))) != user.mfa_revision) {
			throw Revoked("Authentication changed");
		}
	}
	const auto device = claims.find("deviceId");
	if (device == claims.end() || device->is_null() || (device->is_string() && device->get_ref<const std::string&>().empty())) return;
	if (!config.device_sessions_enabled) throw Revoked("Device sessions are not enabled");
	if (!config.device_keys || !device->is_string() || !is_uuid(device->get<std::string>()) || !claims.contains("authentication"))
		throw Revoked("Device session was revoked");
	const auto rows = db.query(
	    "SELECT d.authentication FROM device_credentials d JOIN passkeys p ON p.id=d.root_passkey_id AND "
	    "p.user_id=d.user_id AND p.revoked_at IS NULL WHERE d.id=$1 AND d.user_id=$2 AND d.revoked_at IS NULL "
	    "AND d.expires_at>now() AND d.auth_epoch=$3 AND d.token_key_id=$4 AND d.client_kind='browser' "
	    "AND ((d.proof_public_key IS NULL AND d.proof_project IS NULL AND d.proof_ip_tag IS NULL) OR "
	    "($5<>'' AND d.proof_project=$5 AND d.proof_public_key IS NOT NULL AND d.proof_ip_tag IS NOT NULL))",
	    {device->get<std::string>(), user.sub, std::to_string(user.auth_epoch), config.device_keys->id, service_project});
	if (rows.empty()) throw Revoked("Device session was revoked");
	const auto original = lapilli::json::try_parse(rows.rows[0][0].value_or(""));
	if (!original || !core::jwt::is_authentication_evidence(*original) || !core::jwt::is_authentication_evidence(claims.at("authentication")))
		throw Revoked("Device session was revoked");
	for (const auto* field : {"authTime", "authTimeMs", "revision", "amr"})
		if (claims.at("authentication").at(field) != original->at(field)) throw Revoked("Device session was revoked");
	const auto& methods = original->at("amr");
	for (const auto* method : {"pop", "mfa"})
		if (std::find(methods.begin(), methods.end(), method) == methods.end()) throw Revoked("Device session was revoked");

}

Json verify_user_token(io::Database& db, const Config& config, std::string_view token, std::int64_t now_secs) {
	Json claims;
	try {
		claims = core::jwt::verify_hs256(token, config.jwt_secret, now_secs);
		core::jwt::check_user_access_claims(claims);
	} catch (const core::jwt::JwtError&) {
		throw Revoked("Invalid or expired token");
	}
	assert_user_session_current(db, config, claims);
	return claims;
}

} // namespace cr::app

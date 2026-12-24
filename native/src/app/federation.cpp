// Domain: account-federation
// @spec 2 台目の端末のログインとアカウント連携 (フェデレーション) 設計 / 3. 番号の解決 (サービス境界)
#include "app/federation.hpp"

#include "app/user_session.hpp"

namespace cr::app {

ServiceSubject resolve_service_subject(io::Database& db, const std::string& user_id) {
	// findMembership → (メンバーでなければ) ownsForeignSubject を 1 往復で読む。
	const auto rows = db.query(
	    "SELECT f.id::text AS federation_id, f.subject_id::text AS subject_id, f.primary_user_id::text AS primary_user_id, "
	    "EXISTS (SELECT 1 FROM account_federations o WHERE o.subject_id = $1::uuid) AS owns_subject "
	    "FROM (SELECT 1) AS one "
	    "LEFT JOIN account_federation_members m ON m.user_id = $1::uuid "
	    "LEFT JOIN account_federations f ON f.id = m.federation_id "
	    "LIMIT 1",
	    {user_id});
	ServiceSubject s;
	if (!rows.empty() && rows.at(0, "federation_id")) {
		s.subject = rows.at(0, "subject_id").value_or(user_id);
		s.primary_user_id = rows.at(0, "primary_user_id").value_or(user_id);
		s.federation_id = rows.at(0, "federation_id");
		return s;
	}
	s.subject = user_id;
	s.primary_user_id = user_id;
	s.detached_founder = !rows.empty() && rows.at(0, "owns_subject") == std::optional<std::string>("t");
	return s;
}

std::string primary_user_id_for_subject(io::Database& db, const std::string& subject) {
	const auto rows = db.query("SELECT primary_user_id FROM account_federations WHERE subject_id = $1 LIMIT 1", {subject});
	return rows.empty() ? subject : rows.at(0, "primary_user_id").value_or(subject);
}

std::string get_access_status(io::Database& db, const std::string& user_id) {
	const auto rows = db.query("SELECT access_status FROM users WHERE id = $1 LIMIT 1", {user_id});
	if (rows.empty()) throw AppError(401, "User not found");
	const auto v = rows.at(0, "access_status");
	return v && (*v == "pending" || *v == "active") ? *v : std::string("locked");
}

ServiceSubject require_service_access(io::Database& db, const std::string& user_id) {
	if (get_access_status(db, user_id) == "locked") throw AppError(403, "This account is locked.", "account_locked");
	ServiceSubject resolved = resolve_service_subject(db, user_id);
	if (resolved.detached_founder) {
		throw AppError(403,
		               "This account left its federation while the federation still uses its number. Rejoin or close the federation.",
		               "federation_founder_detached");
	}
	// requireActiveUser (主のアカウント)。
	const std::string primary = get_access_status(db, resolved.primary_user_id);
	if (primary == "pending") {
		throw AppError(403, "This account is waiting for approval. Request access from Cernere.", "approval_required");
	}
	if (primary != "active") throw AppError(403, "This account is locked.", "account_locked");
	return resolved;
}

std::optional<ServiceIdentity> load_service_identity(io::Database& db, const std::string& user_id) {
	const ServiceSubject resolved = resolve_service_subject(db, user_id);
	const auto rows = db.query("SELECT display_name, role FROM users WHERE id = $1 LIMIT 1", {resolved.primary_user_id});
	if (rows.empty()) return std::nullopt;
	ServiceIdentity id;
	id.subject = resolved.subject;
	id.primary_user_id = resolved.primary_user_id;
	id.display_name = rows.at(0, "display_name").value_or("");
	id.role = rows.at(0, "role").value_or("general");
	return id;
}

} // namespace cr::app

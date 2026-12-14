#include "app/federation.hpp"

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

std::optional<ServiceIdentity> load_service_identity(io::Database& db, const std::string& user_id) {
	const ServiceSubject resolved = resolve_service_subject(db, user_id);
	const auto rows = db.query("SELECT display_name, email, role FROM users WHERE id = $1 LIMIT 1", {resolved.primary_user_id});
	if (rows.empty()) return std::nullopt;
	ServiceIdentity id;
	id.subject = resolved.subject;
	id.primary_user_id = resolved.primary_user_id;
	id.display_name = rows.at(0, "display_name").value_or("");
	id.email = rows.at(0, "email");
	id.role = rows.at(0, "role").value_or("general");
	return id;
}

} // namespace cr::app

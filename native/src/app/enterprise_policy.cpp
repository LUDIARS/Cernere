// Domain: enterprise-authentication
// @implements SPEC-ENTERPRISE-OIDC
// @implements SPEC-ENTERPRISE-CONNECTION
// @implements SPEC-ENTERPRISE-AUTH-FACTS
#include "app/enterprise_policy.hpp"

#include <algorithm>
#include <stdexcept>
#include <string_view>

#include "app/command_util.hpp"
#include "core/integer.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"

namespace cr::app::enterprise {

namespace {

std::optional<Connection> read_connection(io::Database& db, const std::string& where, const std::string& value) {
	if (value.empty() || value.contains('\0')) return std::nullopt;
	const auto rows = db.query(
	    "SELECT project_key, organization_id::text AS organization_id, oidc_client_id, team_domain, audience, require_mfa, "
	    "max_authentication_age, max_session_seconds, is_active, revision::text AS revision FROM enterprise_connections WHERE " +
	        where + " = $1 LIMIT 1",
	    {value});
	if (rows.empty()) return std::nullopt;
	const auto text = [&rows](const char* column) { return rows.at(0, column).value(); };
	Connection c;
	c.project_key = text("project_key");
	c.organization_id = text("organization_id");
	c.client_id = text("oidc_client_id");
	c.team_domain = text("team_domain");
	c.audience = text("audience");
	c.revision = text("revision");
	c.require_mfa = text("require_mfa") == "t";
	c.active = text("is_active") == "t";
	c.max_authentication_age = core::require_integer<std::int64_t>(text("max_authentication_age"));
	c.max_session_seconds = core::require_integer<std::int64_t>(text("max_session_seconds"));
	return c;
}

} // namespace

std::optional<Connection> find_connection(io::Database& db, const std::string& project_key) {
	return read_connection(db, "project_key", project_key);
}

std::optional<Connection> connection_for_client(io::Database& db, const std::string& client_id) {
	return read_connection(db, "oidc_client_id", client_id);
}

Connection require_connection(io::Database& db, const std::string& project_key) {
	auto connection = find_connection(db, project_key);
	if (!connection || !connection->active) throw AppError(403, "Enterprise connection is disabled or missing");
	const auto rows = db.query("SELECT p.is_active AND c.is_active AS active, c.redirect_uris FROM managed_projects p, oidc_clients c "
	                           "WHERE p.key = $1 AND c.client_id = $2",
	                           {project_key, connection->client_id});
	const Json expected = Json::array({"https://" + connection->team_domain + "/cdn-cgi/access/callback"});
	if (rows.empty() || rows.rows[0][0] != io::PgValue("t") || cmd::parse_jsonb(rows.rows[0][1]) != expected) {
		throw AppError(403, "Enterprise application or OIDC client is disabled or changed");
	}
	return std::move(*connection);
}

Membership require_membership(io::Database& db, const Connection& connection, const std::string& user_id) {
	const auto rows = db.query("SELECT m.role, " + cmd::iso("m.joined_at") +
	                               ", u.mfa_revision FROM organization_members m JOIN users u ON u.id = m.user_id "
	                               "WHERE m.organization_id = $1 AND m.user_id = $2 LIMIT 1",
	                           {connection.organization_id, user_id});
	if (rows.empty()) throw AppError(403, "Organization membership is required");
	const auto& row = rows.rows[0];
	return {row[0].value(), row[1].value(), core::require_integer<std::int64_t>(row[2].value())};
}

bool is_authentication_current(const Json& evidence, std::int64_t revision, const Requirement* requirement, std::int64_t now_ms) {
	const auto number = [&evidence](const char* key) { return static_cast<std::int64_t>(lapilli::json::js_number_value(evidence.at(key))); };
	const std::int64_t at = number("authTimeMs");
	if (number("revision") != revision || at > now_ms || at / 1000 != number("authTime")) return false;
	if (requirement == nullptr) return true;
	if (requirement->force_reauth && at < requirement->created_at_ms) return false;
	return !requirement->max_age || *requirement->max_age == 0 || (now_ms - at) / 1000 < *requirement->max_age;
}

Json check_oidc_authentication(io::Database& db, const std::string& client_id, const std::string& user_id, const Json& evidence,
                               const Requirement* requirement, const Json& previous) {
	const auto configured = connection_for_client(db, client_id);
	const bool authenticated = !evidence.is_null();
	if (authenticated && !core::jwt::is_authentication_evidence(evidence)) throw std::runtime_error("stored authentication evidence is malformed");
	if (!authenticated && (configured || !previous.is_null() || (requirement != nullptr && (requirement->force_reauth || requirement->max_age)))) {
		throw AppError(401, "再認証が必要です。パスキー、またはパスワードと MFA でログインしてください。");
	}
	const std::int64_t now = core::now_ms();
	if (authenticated) {
		const auto rows = db.query("SELECT mfa_revision FROM users WHERE id = $1 LIMIT 1", {user_id});
		if (rows.empty() || !is_authentication_current(evidence, core::require_integer<std::int64_t>(rows.rows[0][0].value()), requirement, now)) {
			throw AppError(401, "認証が古くなりました。再度ログインしてください。");
		}
	}
	if (!configured) {
		if (!previous.is_null()) throw AppError(403, "Enterprise connection was removed");
		return nullptr;
	}
	if (requirement == nullptr && previous.is_null()) throw AppError(403, "Enterprise connection changed after consent");
	const auto connection = require_connection(db, configured->project_key);
	const auto member = require_membership(db, connection, user_id);
	const auto& amr = evidence.at("amr");
	if (connection.require_mfa && std::find(amr.begin(), amr.end(), "mfa") == amr.end()) {
		throw AppError(401, "企業ポリシーには MFA が必要です。パスキー、または MFA を設定して再度ログインしてください。");
	}
	const auto number = [](const Json& object, const char* key) {
		return static_cast<std::int64_t>(lapilli::json::js_number_value(object.at(key)));
	};
	const std::int64_t expires_at = !previous.is_null() ? number(previous, "expiresAt")
	                                                    : std::min(number(evidence, "authTime") + connection.max_authentication_age,
	                                                               now / 1000 + connection.max_session_seconds);
	if (expires_at <= now / 1000 || now >= number(evidence, "authTimeMs") + connection.max_authentication_age * 1000) {
		throw AppError(401, "企業認証の有効期間を過ぎました。再度ログインしてください。");
	}
	Json grant = Json::object();
	grant["projectKey"] = connection.project_key;
	grant["organizationId"] = connection.organization_id;
	grant["revision"] = connection.revision;
	grant["role"] = member.role;
	grant["joinedAt"] = member.joined_at;
	grant["expiresAt"] = expires_at;
	if (!previous.is_null()) {
		for (const char* key : {"projectKey", "organizationId", "revision", "role", "joinedAt"}) {
			if (previous.at(key) != grant.at(key)) throw AppError(403, "Enterprise authorization changed");
		}
	}
	return grant;
}

void add_enterprise_claims(Json& claims, const Json& grant) {
	if (grant.is_null()) return;
	claims["cr_project"] = grant.at("projectKey");
	claims["cr_organization"] = grant.at("organizationId");
	claims["cr_organization_role"] = grant.at("role");
	claims["cr_connection_revision"] = grant.at("revision");
}

} // namespace cr::app::enterprise

// Domain: enterprise-authentication
// @implements SPEC-ENTERPRISE-OIDC
// @implements SPEC-ENTERPRISE-CONNECTION
// @implements SPEC-ENTERPRISE-AUTH-FACTS
#pragma once
// 企業接続 (enterprise_connections) の参照と、OIDC の発行に要る認証の条件
// (enterprise/connections.ts の読み取り側・enterprise/oidc-policy.ts・lib/authentication-freshness.ts)。

#include <cstdint>
#include <optional>
#include <string>

#include "app/user_session.hpp"
#include "io/pg.hpp"

namespace cr::app::enterprise {

struct Connection {
	std::string project_key, organization_id, client_id, team_domain, audience, revision;
	bool require_mfa = true;
	bool active = false;
	std::int64_t max_authentication_age = 0;
	std::int64_t max_session_seconds = 0;
};
/** findConnection / connectionForClient。無ければ nullopt。 */
std::optional<Connection> find_connection(io::Database& db, const std::string& project_key);
std::optional<Connection> connection_for_client(io::Database& db, const std::string& client_id);
/** requireConnection: 接続・サービス・client が有効で、redirect が Cloudflare の決まった 1 本であること。違えば 403。 */
Connection require_connection(io::Database& db, const std::string& project_key);

struct Membership {
	std::string role;
	std::string joined_at; // ISO 8601
	std::int64_t mfa_revision = 0;
};
/** requireMembership: 組織の一員でなければ 403。 */
Membership require_membership(io::Database& db, const Connection& connection, const std::string& user_id);

/** authorize の prompt / max_age から決まる、認証の新しさの条件。 */
struct Requirement {
	std::int64_t created_at_ms = 0;
	bool force_reauth = false;
	std::optional<std::int64_t> max_age;
};
/** isAuthenticationCurrent。新しさは要素を確かめた時刻で測る (token を発行した時刻ではない)。 */
bool is_authentication_current(const Json& evidence, std::int64_t revision, const Requirement* requirement, std::int64_t now_ms);

/**
 * checkOidcAuthentication: この client に渡してよい認証か。企業接続の client なら EnterpriseGrant の JSON
 * (projectKey・organizationId・revision・role・joinedAt・expiresAt)、それ以外は null を返す。
 * requirement は承認の前、previous は承認のあとの確かめ直しで渡す。だめなら AppError (401 は再認証で直るもの)。
 */
Json check_oidc_authentication(io::Database& db, const std::string& client_id, const std::string& user_id, const Json& evidence,
                               const Requirement* requirement, const Json& previous = nullptr);

/** enterpriseOidcClaims を claims へ足す (grant が null なら何もしない)。 */
void add_enterprise_claims(Json& claims, const Json& grant);

} // namespace cr::app::enterprise

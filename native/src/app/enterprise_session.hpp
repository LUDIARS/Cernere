// Domain: enterprise-authentication
// @implements SPEC-ENTERPRISE-ASSERTION
// @implements SPEC-ENTERPRISE-SESSION
#pragma once
// 企業認証のセッション (enterprise/cloudflare-assertion.ts・session-store.ts・sessions.ts)。
//
// Cloudflare Access の署名付き assertion から、期限を延ばせない ces_ token を出す。使うたびに、今の接続・対応付け・
// 所属・役割・認証の世代と照らし、1 つでも変わっていれば断る。/ws/project の enterprise.* だけの入口。

#include <cstdint>
#include <string>
#include <vector>

#include "app/enterprise_policy.hpp"
#include "app/project_dispatch.hpp"

namespace cr::app::enterprise {

/** 署名付き assertion から確かめた認証。メールでの対応付けはしない。 */
struct Authentication {
	std::string subject; // Cloudflare の subject
	std::string user_id; // Cernere の OIDC でログインした本人 (cr_user_id)
	std::int64_t auth_time = 0;
	std::vector<std::string> amr;
	std::int64_t expires_at = 0;
	std::int64_t issued_at = 0;
	std::int64_t revision = 0;
};
/** verifyCloudflareAuthentication。だめなら AppError(401)。理由は返さない。 */
Authentication verify_cloudflare(External& external, const Connection& connection, const std::string& assertion, std::int64_t now_ms);

/** subjectHash: DB には subject そのものを置かない。 */
std::string subject_hash(const std::string& subject);
/** revokeEnterpriseUser: 対応付けを止める。止めたものが無ければ false。 */
bool revoke_user(io::Database& db, const std::string& project_key, const std::string& user_id);

/** enterprise.login / verify / refresh / logout / revoke_user。 */
void register_project_commands(ProjectDispatcher& dispatcher);

} // namespace cr::app::enterprise

#pragma once
// Cloudflare Access の assertion によるログイン (auth/edge-assertion.ts・edge-identity.ts)。
//
// サービス (Hub) が渡した assertion を Cernere 自身が検証し、対応する利用者の authCode を返す。
// Hub の主張 (メール・グループ) は使わない。判定できないときは通さない。/ws/project だけの入口。

#include <cstdint>
#include <optional>
#include <string>

#include "app/edge_bindings.hpp"
#include "app/project_dispatch.hpp"

namespace cr::app::edge {

/** 拒否の理由 (EdgeRejectReason)。文言はそのままサービスへ返る。 */
class Rejected : public std::runtime_error {
public:
	using std::runtime_error::runtime_error;
};

struct Claims {
	std::string email; // 小文字
	std::string cf_sub;
	std::optional<std::string> idp_subject;
	std::optional<std::string> identity_nonce;
	std::optional<std::string> custom_name;
};
/** verifyEdgeAssertion: 署名・iss・aud・期限・サービストークン・メールの domain。DB / Redis に触れない。だめなら Rejected。 */
Claims verify_assertion(External& external, const Binding& binding, const std::string& assertion, std::int64_t now_ms);

/** get-identity の応答 (Redis に置く形)。取れなければ null。問い合わせるのは Cernere だけ。 */
Json fetch_identity(External& external, io::Redis& redis, const std::string& team_domain, const std::optional<std::string>& nonce,
                    const std::string& cf_authorization);

/** auth.edge_assertion。 */
Json project_login(ProjectCommandContext& ctx, const Json& payload);

} // namespace cr::app::edge

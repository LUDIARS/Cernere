// Domain: oidc-provider
// @spec OIDC Provider (Cernere を IdP とする OpenID Connect) / 3. フロー詳細
#pragma once
// OIDC の認可コードの流れ (oidc/provider.ts・oidc/store.ts)。HTTP の形は app/oidc_http が受け持つ。
//
//   GET /oidc/authorize → oidc:req:<id> (10 分) → 同意の画面 → approve → oidc:code:<code> (2 分、1 回限り)
//   → POST /oidc/token → id_token と oidc:at:<token> → GET /oidc/userinfo
//
// Redis の記録は Node 版と同じ形なので、並行稼働の間は互いの続きを受け取れる。
// 承認・交換・userinfo のたびに、元のセッションの失効・許可状態・企業接続の条件を確かめ直す。

#include <optional>
#include <string>

#include "app/mcp.hpp"
#include "app/oidc_clients.hpp"
#include "app/oidc_keys.hpp"
#include "lapilli/url.hpp"

namespace cr::app::oidc {

struct Provider {
	io::Database& db;
	io::Redis& redis;
	const Config& config;
	const OidcKeys& keys;
};

struct Authorization {
	/** 同意の画面へ渡す request_id。空なら url (redirect_uri にエラーを付けたもの) へ返す。 */
	std::string request_id;
	std::string url;
};
/** createAuthorization。client_id / redirect_uri の誤りは、安全に返す先が無いので AppError(400)。 */
Authorization create_authorization(Provider& p, const lapilli::url::QueryList& query);

/** getConsentInfo。claims はログイン中の利用者のもの。要求が無い・無効になっていれば nullopt。 */
std::optional<Json> consent_info(Provider& p, const std::string& request_id, const std::optional<Json>& claims);

/** approveAuthorization: 認可コードを作り、{"redirectTo": …} を返す。claims は検証済みの利用者 token のもの。 */
Json approve(Provider& p, const std::string& request_id, const Json& claims, const std::optional<Json>& recommended,
             const std::optional<Strings>& mcp_permissions);
/** denyAuthorization。 */
Json deny(Provider& p, const std::string& request_id);

struct TokenRequest {
	ClientCredentials client;
	std::optional<std::string> grant_type, code, redirect_uri, code_verifier;
	mcp::TokenParams mcp;
};
/** exchangeToken。失敗は OAuthError。 */
Json exchange_token(Provider& p, const TokenRequest& request);

/** userinfo。失敗は AppError (受け口は理由を出さずに 401 にする)。 */
Json userinfo(Provider& p, const std::optional<std::string>& access_token);

} // namespace cr::app::oidc

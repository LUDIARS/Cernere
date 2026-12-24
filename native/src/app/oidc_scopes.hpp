// Domain: oidc-provider
// @spec OIDC Provider (Cernere を IdP とする OpenID Connect) / 4. claims
#pragma once
// OIDC の scope・claims・discovery と、MCP の許可の規則 (oidc/scopes.ts・mcp-oauth/policy.ts)。
// DB / Redis に触れない。

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "lapilli/json.hpp"

namespace cr::app::oidc {

using Json = lapilli::json::Json;
using Strings = std::vector<std::string>;

inline constexpr std::int64_t id_token_ttl = 3600;
inline constexpr std::int64_t access_token_ttl = 3600;
inline constexpr std::int64_t auth_code_ttl = 120;
inline constexpr std::int64_t auth_request_ttl = 600;
inline constexpr std::int64_t mcp_access_ttl = 1800;
inline constexpr std::int64_t mcp_refresh_ttl = 2592000;
inline constexpr std::int64_t mcp_challenge_ttl = 60;
inline constexpr const char* mcp_challenge_path = "/oidc/mcp/refresh/challenge";

/** openid / email / profile。 */
const Strings& supported_scopes();
bool contains(const Strings& list, std::string_view item);
/** JSON の文字列の配列 (文字列でない要素は捨てる)。 */
Strings string_list(const Json& value);

/** 空白で分けて返す。 */
Strings split_scope(std::string_view raw);
/** parseScope: 対応する scope だけを、届いた順で。 */
Strings parse_scope(std::string_view raw);

/** id_token / userinfo に載せる元の利用者。id は連携番号、ほかは主のアカウントの値。 */
struct ClaimUser {
	std::string id;
	std::optional<std::string> email, display_name, login, avatar_url;
	bool verified_identity = false;
};
/** buildClaims。メールの無い利用者には、配送に使わない cr_access_email を載せる。 */
Json build_claims(const ClaimUser& user, const Strings& scope, const std::string& issuer);
/** discoveryDocument。 */
Json discovery(const std::string& issuer);

/** "mcp:<対象>:<操作>" の形か。 */
bool is_mcp_permission(std::string_view key);
/** effectiveMcpPermissions: 要求・許可・同意のすべてにあるものを、重複なしで要求の順に。 */
Strings effective_permissions(const Strings& requested, const Strings& allowed, const Strings& consented);
/** isMcpResource: https の URL。空白・逆斜線・フラグメント・利用者情報は不可。 */
bool is_mcp_resource(std::string_view resource);
/** allowedDcrRedirect: 自己登録の redirect。書かれた host がそのまま許可の一覧にあること。 */
bool allowed_dcr_redirect(const std::string& uri, const std::set<std::string>& hosts);

/** URL の query に params を設定する (searchParams.set。空の値は飛ばす)。 */
std::string append_query(const std::string& base, const std::vector<std::pair<std::string, std::string>>& params);

} // namespace cr::app::oidc

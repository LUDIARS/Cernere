// Domain: mcp-oauth
// @spec サービス別 MCP OAuth
#pragma once
// MCP の認可 (server/src/mcp-oauth/): connector・端末・grant・token と、その /auth モジュール。
//
// token は推測できない乱数で、DB には HMAC だけを置く。refresh token は 1 回限りで、使い終わったものが
// もう一度届いたら grant ごと失効させる (盗まれた token と本人の token を見分けられないため)。
// 正本は DB。Redis (mcp:oauth:access:<hash>) は access token の期限だけを持つ。

#include <cstdint>
#include <optional>
#include <string>

#include "app/dispatch.hpp"
#include "app/oidc_clients.hpp"
#include "app/oidc_scopes.hpp"
#include "io/pg.hpp"
#include "io/redis.hpp"

namespace cr::app::mcp {

using oidc::OAuthError;
using oidc::Strings;

struct Context {
	io::Database& db;
	io::Redis& redis;
	const Config& config;
};

struct Connector {
	std::string id, project_key, resource;
	std::optional<std::string> client_id;
	Strings allowed_permissions;
	bool require_device_challenge = true;
	bool active = false;
	std::int64_t access_ttl = 0;
	std::int64_t refresh_ttl = 0;
};

/** 認可が結び付く connector (McpAuthorization)。 */
struct Binding {
	std::string connector_id, project_key, resource;
};

/** selectMcpConnector: この client がこの resource に使える connector。client 専用のものを共用より先に採る。 */
std::optional<Connector> select_connector(io::Database& db, const std::string& client_id, const std::string& resource,
                                          const std::optional<std::string>& project_key);
/** currentMcpConnector: 今も有効で、binding と同じ connector。 */
std::optional<Connector> current_connector(io::Database& db, const Binding& binding, const std::string& client_id);
/** readMcpDevice: この利用者が使える端末の公開鍵 (SPKI の base64url)。使えなければ nullopt。 */
std::optional<std::string> read_device(io::Database& db, const Config& config, const std::string& device_id, const std::string& user_id,
                                       const std::string& project_key, std::int64_t auth_epoch);

/** /oidc/token の MCP の項目。 */
struct TokenParams {
	std::optional<std::string> refresh_token, resource, device_id, challenge_id, challenge_response;
};
/** issueMcpTokens。code は oidc:code:* の記録で、mcp を持つもの。 */
Json issue_tokens(Context& ctx, const Json& code, const TokenParams& params);
/** rotateMcpTokens。 */
Json rotate_tokens(Context& ctx, const std::string& client_id, const TokenParams& params);

/** POST /oidc/register (自己登録)。fields は要求の項目。 */
Json register_dynamic_client(Context& ctx, const Json& fields);
/** POST /oidc/mcp/refresh/challenge。 */
Json create_refresh_challenge(Context& ctx, const Json& fields);
/** POST /oidc/introspect。資格情報はサービス (managed_projects) のもの。 */
Json introspect(Context& ctx, const oidc::ClientCredentials& caller, const std::optional<std::string>& token,
                const std::optional<std::string>& resource);
/** POST /oidc/revoke。ほかの client の token は黙って何もしない。 */
void revoke_token(Context& ctx, const std::string& client_id, const std::optional<std::string>& token);

/** mcp_connector・mcp_grant・mcp_device を登録する。 */
void register_mcp_commands(Dispatcher& dispatcher);

} // namespace cr::app::mcp

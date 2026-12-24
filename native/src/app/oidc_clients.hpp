// Domain: oidc-provider
// @spec OIDC Provider (Cernere を IdP とする OpenID Connect) / 5. クライアント (RP) 管理
#pragma once
// OIDC の RP (Cernere を IdP として使うアプリ) の登録 (oidc/clients.ts) と、管理用の /auth モジュール
// oidc_client・oidc_keys (commands.ts)。client_secret は bcrypt のハッシュだけを保存し、平文は発行時に 1 度だけ返す。

#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "app/dispatch.hpp"
#include "app/oidc_keys.hpp"
#include "app/oidc_scopes.hpp"
#include "io/pg.hpp"

namespace cr::app::oidc {

/** OAuth の失敗。文言は相手に見せてよいものだけにする (oidc/error.ts の OidcError)。 */
class OAuthError : public std::runtime_error {
public:
	OAuthError(std::string error, const std::string& description, int status = 400)
	    : std::runtime_error(description), error_(std::move(error)), status_(status) {}
	[[nodiscard]] const std::string& error() const noexcept { return error_; }
	[[nodiscard]] int status() const noexcept { return status_; }

private:
	std::string error_;
	int status_;
};

struct Client {
	std::string client_id;
	std::string name;
	std::string secret_hash;
	std::string auth_method; // none | client_secret_basic | client_secret_post
	Strings redirect_uris;
	Strings scopes;
	bool active = false;
	bool mcp_only = false;
	Json consent;
	/** 管理画面へ返す形 (ハッシュを含まない)。 */
	Json view;

	/** 登録した redirect_uri と完全に一致するか。 */
	[[nodiscard]] bool allows_redirect(const std::string& uri) const { return contains(redirect_uris, uri); }
};

std::optional<Client> find_client(io::Database& db, const std::string& client_id);

/** 要求に書かれた client の資格情報。method は届き方 (client_secret_basic / client_secret_post。無ければ nullopt)。 */
struct ClientCredentials {
	std::optional<std::string> id, secret, method;
};
/** authenticateClient (oidc/provider.ts): 有効な client と、その認証の方式・secret を確かめる。失敗は OAuthError(invalid_client, 401)。 */
Client authenticate_client(io::Database& db, const ClientCredentials& credentials);

struct Registered {
	Client client;
	std::optional<std::string> secret; // 公開 client (none) には無い
};
/**
 * registerClient。input は name・redirectUris (redirect_uris)・scopes・token_endpoint_auth_method・mcp_only。
 * mcp_registration は MCP の自己登録で、MCP 専用の client になる。入力の誤りは AppError(400)。
 */
Registered register_client(io::Database& db, const Json& input, const std::optional<std::string>& created_by, bool mcp_registration);

/** oidc_client.* と oidc_keys.status を登録する。keys は dispatcher より長く生きること。 */
void register_client_commands(Dispatcher& dispatcher, const OidcKeys& keys);

} // namespace cr::app::oidc

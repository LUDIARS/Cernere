// Domain: authentication
// @implements SPEC-COMPOSITE-PROJECT-PKCE
#pragma once
// authCode と Composite の宛先 (auth/auth-code-store.ts・lib/crypto/pkce.ts・project/composite-origin-policy.ts・
// auth/composite-redirect.ts の読む側・auth/composite-grant.ts・http/cernere-origin.ts・http/export-auth.ts・
// project/service-scopes.ts)。

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include "app/config.hpp"
#include "io/pg.hpp"
#include "io/redis.hpp"
#include "lapilli/json.hpp"

namespace cr::app {

using Json = lapilli::json::Json;

inline constexpr std::int64_t composite_auth_code_ttl_seconds = 60;
inline constexpr std::int64_t composite_grant_ttl_seconds = 900;

/** isPkceS256Challenge: 43 文字の正準な base64url。 */
bool is_pkce_s256_challenge(const Json& value);
bool is_pkce_s256_challenge(std::string_view value);
/** verifyPkceS256 (RFC 7636 S256。plain は受けない)。 */
bool verify_pkce_s256(std::string_view code_verifier, std::string_view code_challenge);

/** AuthCodeExchangeExpectation。audience は service | cernere | kiosk。 */
struct AuthCodeExpectation {
	std::string audience;
	std::string project_key; // service / kiosk
	std::string origin;      // cernere
	std::string code_verifier; // service / cernere
};

/**
 * AuthCodeStore.consume: 形の合う code だけ GETDEL で使い切り (合わない試みでも code は消える)、
 * 中身が期待と合えば {version, binding, subject} を返す。
 */
std::optional<Json> consume_auth_code(io::Redis& redis, std::string_view code, const AuthCodeExpectation& expected);
/** AuthCodeStore.issue (テストと、後で移す発行側のため)。 */
std::string issue_auth_code(io::Redis& redis, const Json& binding, const Json& subject);

/** isOriginAllowed / isCompositeOrigin / declaredCompositeOrigins。 */
bool is_origin_allowed(std::string_view target, const std::vector<std::string>& allowed_origins);
bool is_composite_origin(const Json& value, std::string_view project_key, bool development);
std::vector<std::string> declared_composite_origins(const Json& definition, std::string_view project_key, bool development);

/** projectCompositeTarget: client_id の project が有効で、target の origin を宣言していること。違えば 401。行を返す。 */
struct CompositeProject {
	std::string key;
	std::string client_id;
	Json schema_definition;
};
CompositeProject project_composite_target(io::Database& db, const Config& config, const std::string& client_id,
                                          std::string_view target);
/** 登録に hub_url が無い。利用者が入れないサービスなので、そのログインも無い。 */
class UnregisteredHub : public std::runtime_error {
public:
	UnregisteredHub() : std::runtime_error("Composite hub_url is not registered") {}
};

/** registeredHubUrl: 宣言の hub_url が Composite の origin であること (違えば例外 = 500)。 */
std::string registered_hub_url(const Json& definition, std::string_view project_key, bool development);

/** createCompositeGrant: Redis に 900 秒置いて id を返す。input は version / issuedAt を除いた中身。 */
std::string create_composite_grant(io::Redis& redis, Json input);

/** isCernereFrontendOrigin。 */
bool is_cernere_frontend_origin(const Config& config, std::string_view origin);

/** declaredServiceScopes: 形の合うものだけ、重複なし・昇順。 */
Json declared_service_scopes(const Json& definition);
Json declared_service_scopes(const io::PgValue& raw_definition);

/** requireExportAuth の結果。kind は project | admin。 */
struct ExportPrincipal {
	std::string kind;
	std::string subject;
	std::string project_key;
};
ExportPrincipal require_export_auth(io::Database& db, const Config& config, const std::string& auth_header,
                                    const std::string& scope);

} // namespace cr::app

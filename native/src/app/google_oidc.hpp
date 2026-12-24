// Domain: authentication
// @implements SPEC-GOOGLE-OIDC-REQUEST
// @implements SPEC-GOOGLE-OIDC-VERIFICATION
#pragma once
// Google の認可コードの流れ (auth/google-oidc-client.ts・google-oidc-request.ts・google-id-token.ts)。
// アカウント連携で「この Google アカウントの本人」を確かめるためだけに使い、Google の token は保存しない。

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "app/config.hpp"
#include "app/external.hpp"
#include "app/user_session.hpp"
#include "io/redis.hpp"

namespace cr::app::google {

struct Identity {
	std::string sub;
	std::optional<std::string> name;
	std::optional<std::string> picture;
};

struct Expected {
	std::string client_id;
	std::string nonce;
	std::vector<std::string> hosted_domains;
};

/** verifyGoogleIdToken。合わなければ AppError(401)、鍵を取れなければ AppError(503)。 */
Identity verify_id_token(External& external, const std::string& token, const Expected& expected, std::int64_t now_ms);

/** startGoogleOidc: state に結び付けた nonce と PKCE を Redis (600 秒) に置き、認可の URL を返す。 */
std::string start(io::Redis& redis, const Config& config, const std::string& state);

/** completeGoogleOidc: state の記録を一度だけ使い、コードを交換して ID token を確かめる。 */
Identity complete(External& external, io::Redis& redis, const Config& config, const std::string& state, const std::string& code);

} // namespace cr::app::google

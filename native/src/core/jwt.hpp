// Domain: authentication
// @spec トークン用途・既定値・共通プロフィールの境界 / トークン用途の分離
#pragma once
// JWT HS256 (server/src/auth/jwt.ts の jsonwebtoken の使い方だけを移す)。
//
// - 署名: header {"alg":"HS256","typ":"JWT"}、claims の後ろに iat (秒)、expires_in があれば exp = iat + expires_in。
// - 検証: alg は HS256 だけ、署名は定数時間で比較、exp <= now は期限切れ、nbf > now は未発効
//   (jsonwebtoken の既定: clockTolerance 0)。
// - 用途ごとの形の検査 (verifyTypedClaims / verifyToken / verifyToolToken / verifyProjectToken の
//   DB に触れない部分) もここに置く。失効の確認 (DB) は app/user_session。

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include "lapilli/json.hpp"

namespace cr::core::jwt {

using Json = lapilli::json::Json;

enum class JwtErrorKind { malformed, algorithm, signature, expired, not_before, claims };

class JwtError : public std::runtime_error {
public:
	JwtError(JwtErrorKind kind, const std::string& what) : std::runtime_error(what), kind_(kind) {}
	[[nodiscard]] JwtErrorKind kind() const noexcept { return kind_; }

private:
	JwtErrorKind kind_;
};

/** 1 トークンの上限。Cernere が発行する JWT は 2 KiB 未満。WS の subprotocol・クエリから来るので先に切る。 */
inline constexpr std::size_t max_token_bytes = 16 * 1024;

/** jwt.sign(claims, secret, { expiresIn }) 相当。claims は object。iat / exp は上書きする。 */
std::string sign_hs256(const Json& claims, std::string_view secret, std::int64_t now_secs,
                       std::optional<std::int64_t> expires_in_secs);

/** jwt.verify(token, secret, { algorithms: ["HS256"] }) 相当。失敗は JwtError。 */
Json verify_hs256(std::string_view token, std::string_view secret, std::int64_t now_secs);

/** JS の Number.isInteger (JSON の 5.0 も整数)。 */
bool is_js_integer(const Json& value);
/** Number.isSafeInteger。 */
bool is_js_safe_integer(const Json& value);

/** verifyTypedClaims: tokenType・sub (空白だけは不可)・iat/exp が整数で exp > iat。違えば JwtError(claims)。 */
void check_typed_claims(const Json& claims, std::string_view token_type);

/**
 * verifyToken (user_access) の DB に触れない検査: typed claims + role が空白でない文字列、owner/scopes/projectKey が無い、
 * authEpoch / mfaRevision は 0 以上の安全な整数、deviceId は文字列、authentication は AuthenticationEvidence の形。
 */
void check_user_access_claims(const Json& claims);
/** verifyToolToken: owner (空白不可)・scopes は文字列配列、role / projectKey が無い。 */
void check_tool_claims(const Json& claims);
/** verifyProjectToken: tokenType == "project"。 */
void check_project_claims(const Json& claims);

/** lib/authentication-evidence.ts の厳格な形 (authTime/authTimeMs/revision は 0 以上の整数、amr は 1〜4 個の pwd|otp|mfa|pop、他のキー不可)。 */
bool is_authentication_evidence(const Json& value);

/** "Bearer <token>" から token (extractBearerToken)。 */
std::optional<std::string> extract_bearer(std::string_view header);

} // namespace cr::core::jwt

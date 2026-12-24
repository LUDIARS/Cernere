// Domain: authentication
// @spec PASETO 署名鍵 (project-token) の生成・設定
#pragma once
// PASETO v4.public (Ed25519) — server/src/auth/paseto.ts が使う npm `paseto` 3.x の V4.sign / V4.verify と同じ結果。
//
// - 署名: m = JSON.stringify(claims。kid を渡せば末尾に "kid")、sig = Ed25519(PAE("v4.public.", m, footer, implicit))、
//   token = "v4.public." + b64url(m || sig) [+ "." + b64url(footer)]。Ed25519 は決定的なので Node と 1 バイトも違わない。
// - 検証: 署名 → payload は JSON object → 主張の検査 (assert_payload.js と同じ: iss/sub/aud は文字列で一致、
//   iat が未来なら失敗、nbf が未来なら失敗、exp <= now なら失敗、日時は ISO 8601 の文字列)。
// - Node 版との違い (安全側): トークンは 16 KiB まで、base64url は正準形だけ、日時は toISOString の形
//   (YYYY-MM-DDTHH:MM:SS[.mmm](Z|+00:00)) だけを受ける。Cernere が発行するトークンはすべてこの形。

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "lapilli/json.hpp"

namespace cr::core::paseto {

using Json = lapilli::json::Json;

enum class PasetoErrorKind {
	invalid,              // 形が違う (PasetoInvalid)
	verification_failed,  // 署名が合わない (PasetoVerificationFailed)
	claim_invalid,        // 主張の検査に落ちた (PasetoClaimInvalid)
	key,                  // 鍵の長さ・形が違う
};

class PasetoError : public std::runtime_error {
public:
	PasetoError(PasetoErrorKind kind, const std::string& what) : std::runtime_error(what), kind_(kind) {}
	[[nodiscard]] PasetoErrorKind kind() const noexcept { return kind_; }

private:
	PasetoErrorKind kind_;
};

inline constexpr std::string_view v4_public_header = "v4.public.";
inline constexpr std::size_t max_token_bytes = 16 * 1024;

/** PAE (Pre-Authentication Encoding): LE64(n) || (LE64(len) || piece)*。 */
std::string pae(const std::vector<std::string_view>& pieces);

/** Ed25519 の 32 バイトの seed から公開鍵 (32 バイト) を作る。 */
std::string ed25519_public_from_seed(std::string_view seed);

/** 生のメッセージに v4.public の署名を付ける (V4.sign の payload が Buffer のとき)。 */
std::string sign_v4_public(std::string_view message, std::string_view seed, std::string_view footer = {},
                           std::string_view implicit_assertion = {});

struct Verified {
	std::string message;
	std::string footer;
};

/** 署名だけを確かめる (V4.verify の buffer: true)。失敗は PasetoError (invalid / verification_failed / key)。 */
Verified verify_v4_public(std::string_view token, std::string_view public_key, std::string_view implicit_assertion = {});

/** V4.sign(claims, key, { kid, iat: false }) 相当。claims は object。kid があれば末尾に足す (既にあれば上書き)。 */
std::string sign_claims(const Json& claims, std::string_view seed, const std::optional<std::string>& kid);

struct ConsumeOptions {
	std::int64_t now_ms = 0;
	std::optional<std::string> audience;
	std::optional<std::string> issuer;
	std::optional<std::string> subject;
	std::int64_t clock_tolerance_ms = 0;
	bool ignore_exp = false;
	bool ignore_nbf = false;
	bool ignore_iat = false;
	std::optional<std::int64_t> max_token_age_ms;
};

/** payload (JSON object) の主張を assert_payload.js と同じ順で確かめる。失敗は PasetoError(claim_invalid)。 */
void assert_claims(const Json& payload, const ConsumeOptions& options);

/** V4.verify(token, key, options) 相当: 署名 → JSON object → assert_claims。payload を返す。 */
Json verify_claims(std::string_view token, std::string_view public_key, const ConsumeOptions& options);

} // namespace cr::core::paseto

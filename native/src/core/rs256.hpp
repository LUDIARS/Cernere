// Domain: authentication
// @implements SPEC-GOOGLE-OIDC-VERIFICATION
#pragma once
// 外部の発行者が署名した JWT (RS256) の検証。jsonwebtoken の decode({complete:true}) と
// verify({algorithms:["RS256"], clockTimestamp, clockTolerance}) の使い方だけを移す。
// aud / iss と、用途ごとの claim の検査は呼び出し側で行う (拒否の理由が呼び出し側ごとに違うため)。

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "core/jwt.hpp"
#include "core/rsa.hpp"

namespace cr::core::rs256 {

using Json = lapilli::json::Json;

/** 署名を確かめる前のヘッダ。鍵 (kid) を選ぶためだけに使う。alg が RS256 でない・形が違うなら nullopt。 */
std::optional<std::string> key_id(std::string_view token);

/** 署名・nbf・exp を確かめて payload を返す。失敗は jwt::JwtError (signature / not_before / expired / claims)。 */
Json verify(std::string_view token, const rsa::Key& key, std::int64_t now_secs, std::int64_t tolerance_secs);

/** payload.aud (文字列か配列) が audience をそのまま含むか。 */
bool has_audience(const Json& payload, std::string_view audience);

} // namespace cr::core::rs256

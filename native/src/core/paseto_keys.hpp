// Domain: authentication
// @spec PASETO 署名鍵 (project-token) の生成・設定
#pragma once
// PASETO の鍵 (auth/paseto.ts の loadKeys / getPublicKeys / signPasetoClaims / signProjectToken / verifyPasetoClaims)。
//
// - CERNERE_PASETO_SECRET_KEY (32 バイトの seed か 64 バイトの seed || public) と CERNERE_PASETO_PUBLIC_KEY (32 バイト)
//   が両方あれば有効、どちらかが無ければ無効 (HS256 だけで動く)。CERNERE_PASETO_KID の既定は "v1"。
// - CERNERE_PASETO_PREVIOUS_PUBLIC_KEYS は "kid:base64" のカンマ区切り (検証専用の旧鍵、鍵の入れ替えの間だけ)。
// - 検証は現行 → 旧鍵の順に試し、最後の誤りを "PASETO verification failed: ..." で投げる。audience は必須。
//
// Node 版との違い (安全側): base64 は正準形だけを読む (標準形、だめなら base64url)。Buffer.from は読めない文字を
// 黙って飛ばす。また seed から作った公開鍵が CERNERE_PASETO_PUBLIC_KEY と違えば起動で失敗する (Node 版は確かめず、
// 公開した鍵では検証できないトークンを発行していた)。

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/env.hpp"
#include "core/paseto.hpp"

namespace cr::core::paseto {

struct VerifyKey {
	std::string kid;
	std::string public_key; // 生の 32 バイト
	bool current = false;
};

struct Keyset {
	std::string kid;
	std::string seed;       // 生の 32 バイト
	std::string public_key; // 生の 32 バイト
	std::vector<VerifyKey> verify_keys; // 先頭が現行
};

/** env から読む。署名鍵が無ければ nullopt。形が違えば std::runtime_error("PASETO key load failed: ...")。 */
std::optional<Keyset> load_keys(const EnvSource& env);

/** /.well-known/cernere-public-key の keys ([{kid, alg: "EdDSA", public_key (base64), current}])。無効なら []。 */
Json public_keys_json(const std::optional<Keyset>& keyset);

/** signPasetoClaims: 現行鍵で署名する (kid を末尾に、iat は呼び出し側の値のまま)。 */
std::string sign(const Keyset& keyset, const Json& claims);

struct ProjectTokenParams {
	std::optional<std::string> composite_grant_id; // あれば compositeGrant: {version: 1, id}
	std::string user_id;
	std::string project_key;
	std::string role;
	std::string display_name;
	std::string audience;
	std::int64_t ttl_sec = 15 * 60;
};

/** signProjectToken の claims (並びも Node 版と同じ)。jti は呼び出し側が渡す (crypto.randomUUID)。 */
Json project_claims(const ProjectTokenParams& params, std::int64_t now_ms, const std::string& jti);

/** verifyPasetoClaims: 署名・exp・aud を確かめて payload を返す。失敗は PasetoError(kind は最後の誤り)。 */
Json verify(const Keyset& keyset, std::string_view token, const std::string& expected_audience, std::int64_t now_ms);

/** verifyProjectTokenPaseto: verify に加えて kind == "user_for_project"。 */
Json verify_project_token(const Keyset& keyset, std::string_view token, const std::string& expected_audience,
                          std::int64_t now_ms);

} // namespace cr::core::paseto

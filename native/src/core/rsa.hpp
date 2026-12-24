// Domain: oidc-provider
// @spec OIDC Provider (Cernere を IdP とする OpenID Connect) / 1. 採用フロー / 署名 / 1.1 署名鍵の解決とローテーション
#pragma once
// RSA の鍵と RS256 (auth/oidc-keys.ts の node:crypto と jsonwebtoken の使い方だけを移す)。
// 計算は OpenSSL 3 (EVP) に任せる。鍵は不変なので、複製は同じ鍵を共有する。
// Thread-safety: thread-safe (作ったあと変えない。署名・検証の状態は呼び出しごとに作る)。

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

#include "lapilli/json.hpp"

struct evp_pkey_st;

namespace cr::core::rsa {

using Json = lapilli::json::Json;

class RsaError : public std::runtime_error {
public:
	using std::runtime_error::runtime_error;
};

/** jsonwebtoken 9 が RS256 に要求する下限。 */
inline constexpr int minimum_bits = 2048;

class Key {
public:
	/** PEM の秘密鍵 (PKCS8 / PKCS1)。RSA でない・2048 bit 未満・暗号化された PEM は RsaError。 */
	static Key private_from_pem(std::string_view pem);
	/** PEM の公開鍵 (SPKI / PKCS1)。秘密鍵の PEM なら公開部分を取り出す (createPublicKey と同じ)。 */
	static Key public_from_pem(std::string_view pem);
	/** JWK の n / e (正準な base64url)。 */
	static Key public_from_jwk(const Json& jwk);
	/** 2048 bit の鍵を作る。 */
	static Key generate();

	[[nodiscard]] bool has_private() const { return private_; }
	/** PKCS8 の PEM。秘密鍵が無ければ RsaError。 */
	[[nodiscard]] std::string private_pem() const;
	/** SPKI の PEM。 */
	[[nodiscard]] std::string public_pem() const;
	/** {"kty":"RSA","n":…,"e":…} (KeyObject.export({format:"jwk"}) と同じ並び)。 */
	[[nodiscard]] Json public_jwk() const;

	/** RSASSA-PKCS1-v1_5 / SHA-256。 */
	[[nodiscard]] std::string sign_sha256(std::string_view data) const;
	[[nodiscard]] bool verify_sha256(std::string_view data, std::string_view signature) const;

private:
	Key(std::shared_ptr<evp_pkey_st> key, bool has_private) : key_(std::move(key)), private_(has_private) {}

	std::shared_ptr<evp_pkey_st> key_;
	bool private_ = false;
};

/** jwt.sign(claims, pem, {algorithm:"RS256", keyid, expiresIn}) と同じ並び (alg, typ, kid / claims, iat, exp)。 */
std::string sign_jwt(const Json& claims, const Key& key, const std::string& kid, std::int64_t now_secs, std::int64_t expires_in_secs);

} // namespace cr::core::rsa

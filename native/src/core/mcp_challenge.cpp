// Domain: mcp-oauth
// @spec サービス別 MCP OAuth / 認可と更新 / 端末鍵とチャレンジの形式
#include "core/mcp_challenge.hpp"

#include <memory>
#include <stdexcept>

#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/params.h>
#include <openssl/x509.h>

#include "core/openssl_bytes.hpp"
#include "lapilli/crypto.hpp"

namespace cr::core::mcp_challenge {

namespace {

using Json = lapilli::json::Json;
using lapilli::crypto::base64url_decode;
using lapilli::crypto::base64url_encode;

template <auto Free>
struct Deleter {
	template <class T>
	void operator()(T* p) const noexcept {
		Free(p);
	}
};
using Pkey = std::unique_ptr<EVP_PKEY, Deleter<EVP_PKEY_free>>;
using PkeyCtx = std::unique_ptr<EVP_PKEY_CTX, Deleter<EVP_PKEY_CTX_free>>;
using CipherCtx = std::unique_ptr<EVP_CIPHER_CTX, Deleter<EVP_CIPHER_CTX_free>>;

constexpr int iv_bytes = 12;
constexpr int tag_bytes = 16;

[[noreturn]] void fail() { throw std::runtime_error("MCP refresh challenge failed"); }


Pkey read_public_key(const std::string& encoded) {
	const auto der = base64url_decode(encoded);
	if (!der || der->size() > 512) fail();
	const unsigned char* p = openssl_bytes(*der);
	Pkey key(d2i_PUBKEY(nullptr, &p, static_cast<long>(der->size())));
	char group[32] = {};
	std::size_t size = 0;
	if (!key || p != openssl_bytes(*der) + der->size() || EVP_PKEY_is_a(key.get(), "EC") != 1 ||
	    EVP_PKEY_get_group_name(key.get(), group, sizeof(group), &size) != 1 || std::string_view(group, size) != "prime256v1") {
		fail();
	}
	return key;
}

std::string write_public_key(EVP_PKEY* key) {
	const int size = i2d_PUBKEY(key, nullptr);
	if (size <= 0) fail();
	std::string der(static_cast<std::size_t>(size), '\0');
	unsigned char* p = openssl_bytes(der);
	if (i2d_PUBKEY(key, &p) != size) fail();
	return base64url_encode(der);
}

std::string shared_secret(EVP_PKEY* private_key, EVP_PKEY* peer) {
	const PkeyCtx ctx(EVP_PKEY_CTX_new(private_key, nullptr));
	std::size_t size = 0;
	if (!ctx || EVP_PKEY_derive_init(ctx.get()) != 1 || EVP_PKEY_derive_set_peer(ctx.get(), peer) != 1 ||
	    EVP_PKEY_derive(ctx.get(), nullptr, &size) != 1) {
		fail();
	}
	std::string secret(size, '\0');
	if (EVP_PKEY_derive(ctx.get(), openssl_bytes(secret), &size) != 1) fail();
	secret.resize(size);
	return secret;
}

// hkdfSync("sha256", secret, challengeId, "cernere-mcp-refresh-challenge:" + deviceId, 32)
std::string derive_key(EVP_PKEY* private_key, EVP_PKEY* peer, const std::string& challenge_id, const std::string& device_id) {
	std::string secret = shared_secret(private_key, peer);
	const std::string info = "cernere-mcp-refresh-challenge:" + device_id;
	std::string key(32, '\0');
	const PkeyCtx ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_HKDF, nullptr));
	std::size_t size = key.size();
	const bool ok = ctx && EVP_PKEY_derive_init(ctx.get()) == 1 && EVP_PKEY_CTX_set_hkdf_md(ctx.get(), EVP_sha256()) == 1 &&
	                EVP_PKEY_CTX_set1_hkdf_salt(ctx.get(), openssl_bytes(challenge_id), openssl_length(challenge_id)) == 1 &&
	                EVP_PKEY_CTX_set1_hkdf_key(ctx.get(), openssl_bytes(secret), openssl_length(secret)) == 1 &&
	                EVP_PKEY_CTX_add1_hkdf_info(ctx.get(), openssl_bytes(info), openssl_length(info)) == 1 &&
	                EVP_PKEY_derive(ctx.get(), openssl_bytes(key), &size) == 1 && size == key.size();
	lapilli::crypto::cleanse(secret);
	if (!ok) fail();
	return key;
}

std::string aad(const std::string& challenge_id, const std::string& device_id, const std::string& client_id) {
	return challenge_id + ":" + device_id + ":" + client_id;
}

} // namespace

Json encrypt(std::string_view plaintext, const std::string& challenge_id, const std::string& device_id,
             const std::string& client_id, const std::string& device_public_key) {
	const Pkey device = read_public_key(device_public_key);
	const Pkey ephemeral(EVP_EC_gen("P-256"));
	if (!ephemeral) fail();
	std::string key = derive_key(ephemeral.get(), device.get(), challenge_id, device_id);
	const std::string iv = lapilli::crypto::random_bytes(iv_bytes);
	const std::string extra = aad(challenge_id, device_id, client_id);
	const CipherCtx ctx(EVP_CIPHER_CTX_new());
	std::string text(plaintext.size(), '\0');
	std::string tag(tag_bytes, '\0');
	int size = 0;
	int rest = 0;
	const bool ok = ctx && EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, openssl_bytes(key), openssl_bytes(iv)) == 1 &&
	                EVP_EncryptUpdate(ctx.get(), nullptr, &size, openssl_bytes(extra), openssl_length(extra)) == 1 &&
	                EVP_EncryptUpdate(ctx.get(), openssl_bytes(text), &size, openssl_bytes(plaintext), openssl_length(plaintext)) == 1 &&
	                EVP_EncryptFinal_ex(ctx.get(), openssl_bytes(text) + size, &rest) == 1 &&
	                EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, tag_bytes, tag.data()) == 1;
	lapilli::crypto::cleanse(key);
	if (!ok) fail();
	text.resize(static_cast<std::size_t>(size + rest));
	Json out = Json::object();
	out["challenge_id"] = challenge_id;
	out["algorithm"] = algorithm;
	out["device_id"] = device_id;
	out["ephemeral_public_key"] = write_public_key(ephemeral.get());
	out["iv"] = base64url_encode(iv);
	out["ciphertext"] = base64url_encode(text);
	out["auth_tag"] = base64url_encode(tag);
	return out;
}

std::string decrypt(const Json& challenge, const std::string& client_id, EVP_PKEY* device_private_key) {
	if (challenge.at("algorithm") != algorithm) fail();
	const auto challenge_id = challenge.at("challenge_id").get<std::string>();
	const auto device_id = challenge.at("device_id").get<std::string>();
	const Pkey ephemeral = read_public_key(challenge.at("ephemeral_public_key").get<std::string>());
	const auto iv = base64url_decode(challenge.at("iv").get<std::string>());
	const auto cipher = base64url_decode(challenge.at("ciphertext").get<std::string>());
	auto tag = base64url_decode(challenge.at("auth_tag").get<std::string>());
	if (!iv || !cipher || !tag || iv->size() != iv_bytes || tag->size() != tag_bytes) fail();
	std::string key = derive_key(device_private_key, ephemeral.get(), challenge_id, device_id);
	const std::string extra = aad(challenge_id, device_id, client_id);
	const CipherCtx ctx(EVP_CIPHER_CTX_new());
	std::string text(cipher->size(), '\0');
	int size = 0;
	int rest = 0;
	const bool ok = ctx && EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, openssl_bytes(key), openssl_bytes(*iv)) == 1 &&
	                EVP_DecryptUpdate(ctx.get(), nullptr, &size, openssl_bytes(extra), openssl_length(extra)) == 1 &&
	                EVP_DecryptUpdate(ctx.get(), openssl_bytes(text), &size, openssl_bytes(*cipher), openssl_length(*cipher)) == 1 &&
	                EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, tag_bytes, tag->data()) == 1 &&
	                EVP_DecryptFinal_ex(ctx.get(), openssl_bytes(text) + size, &rest) == 1;
	lapilli::crypto::cleanse(key);
	if (!ok) fail();
	text.resize(static_cast<std::size_t>(size + rest));
	return text;
}

} // namespace cr::core::mcp_challenge

// Domain: authentication
// @spec OAuth トークンの集中管理 (個人データ単一情報源) / 保存時暗号化 (encryption at rest)
#include "core/secret_box.hpp"

#include <memory>

#include <openssl/evp.h>

#include "core/openssl_bytes.hpp"
#include "lapilli/crypto.hpp"

namespace cr::core::secret_box {
namespace {

constexpr std::size_t key_bytes = 32;
constexpr std::size_t iv_bytes = 12;
constexpr std::size_t tag_bytes = 16;
constexpr std::string_view prefix = "v1:";

struct CtxDeleter {
	void operator()(EVP_CIPHER_CTX* c) const noexcept { EVP_CIPHER_CTX_free(c); }
};
using Ctx = std::unique_ptr<EVP_CIPHER_CTX, CtxDeleter>;

Ctx new_ctx() {
	Ctx c(EVP_CIPHER_CTX_new());
	if (!c) throw SecretBoxError("secret-box: EVP_CIPHER_CTX_new failed");
	return c;
}


bool is_hex64(std::string_view s) {
	if (s.size() != 64) return false;
	for (char c : s) {
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
	}
	return true;
}

std::string_view trim(std::string_view s) {
	auto ws = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; };
	while (!s.empty() && ws(s.front())) s.remove_prefix(1);
	while (!s.empty() && ws(s.back())) s.remove_suffix(1);
	return s;
}

} // namespace

std::optional<Key> decode_key(std::string_view raw) {
	const auto t = trim(raw);
	if (is_hex64(t)) {
		if (auto k = lapilli::crypto::from_hex(t)) return Key{std::move(*k)};
	}
	if (auto k = lapilli::crypto::base64_decode(t); k && k->size() == key_bytes) return Key{std::move(*k)};
	if (auto k = lapilli::crypto::base64url_decode(t); k && k->size() == key_bytes) return Key{std::move(*k)};
	if (t.size() == key_bytes) return Key{std::string(t)};
	return std::nullopt;
}

std::optional<Key> load_key(const EnvSource& env) {
	auto raw = env("CERNERE_SECRET_KEY");
	if (!raw || raw->empty()) return std::nullopt;
	auto key = decode_key(*raw);
	if (!key) throw ConfigError("CERNERE_SECRET_KEY must decode to 32 bytes");
	return key;
}

bool is_encrypted(std::string_view stored) noexcept { return stored.starts_with(prefix); }

std::string encrypt(const Key& key, std::string_view plaintext) {
	if (key.bytes.size() != key_bytes) throw SecretBoxError("secret-box: key must be 32 bytes");
	const std::string iv = lapilli::crypto::random_bytes(iv_bytes);
	auto ctx = new_ctx();
	std::string ct(plaintext.size(), '\0');
	std::string tag(tag_bytes, '\0');
	int len = 0;
	int fin = 0;
	if (EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
	    EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(iv_bytes), nullptr) != 1 ||
	    EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr, openssl_bytes(key.bytes), openssl_bytes(iv)) != 1 ||
	    EVP_EncryptUpdate(ctx.get(), openssl_bytes(ct), &len, openssl_bytes(plaintext), openssl_length(plaintext)) != 1 ||
	    EVP_EncryptFinal_ex(ctx.get(), openssl_bytes(ct) + len, &fin) != 1 ||
	    EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, static_cast<int>(tag_bytes), tag.data()) != 1) {
		throw SecretBoxError("secret-box: encryption failed");
	}
	ct.resize(static_cast<std::size_t>(len + fin));
	return std::string(prefix) + lapilli::crypto::base64url_encode(iv) + ":" + lapilli::crypto::base64url_encode(tag) +
	       ":" + lapilli::crypto::base64url_encode(ct);
}

std::string decrypt(const Key& key, std::string_view stored) {
	if (!is_encrypted(stored)) return std::string(stored);
	if (key.bytes.size() != key_bytes) throw SecretBoxError("secret-box: key must be 32 bytes");
	std::string_view rest = stored.substr(prefix.size());
	const auto c1 = rest.find(':');
	const auto c2 = c1 == std::string_view::npos ? c1 : rest.find(':', c1 + 1);
	if (c2 == std::string_view::npos || rest.find(':', c2 + 1) != std::string_view::npos) {
		throw SecretBoxError("secret-box: malformed ciphertext");
	}
	auto iv = lapilli::crypto::base64url_decode(rest.substr(0, c1));
	auto tag = lapilli::crypto::base64url_decode(rest.substr(c1 + 1, c2 - c1 - 1));
	auto ct = lapilli::crypto::base64url_decode(rest.substr(c2 + 1));
	if (!iv || !tag || !ct || iv->size() != iv_bytes || tag->size() != tag_bytes) {
		throw SecretBoxError("secret-box: malformed ciphertext");
	}
	auto ctx = new_ctx();
	std::string pt(ct->size(), '\0');
	int len = 0;
	int fin = 0;
	if (EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
	    EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(iv_bytes), nullptr) != 1 ||
	    EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, openssl_bytes(key.bytes), openssl_bytes(*iv)) != 1 ||
	    EVP_DecryptUpdate(ctx.get(), openssl_bytes(pt), &len, openssl_bytes(*ct), openssl_length(*ct)) != 1 ||
	    EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, static_cast<int>(tag_bytes), tag->data()) != 1 ||
	    EVP_DecryptFinal_ex(ctx.get(), openssl_bytes(pt) + len, &fin) != 1) {
		lapilli::crypto::cleanse(pt);
		throw SecretBoxError("secret-box: authentication failed");
	}
	pt.resize(static_cast<std::size_t>(len + fin));
	return pt;
}

} // namespace cr::core::secret_box

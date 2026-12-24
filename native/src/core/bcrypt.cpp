// Domain: authentication
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 1. 依存の棚卸し (移行前 → 判断) / 移行後の C++ 依存 (閉じた許可リスト)
#include "core/bcrypt.hpp"

#include <crypt.h>
#include <openssl/crypto.h>

#include <algorithm>
#include <memory>

namespace cr::core::bcrypt {

namespace {

constexpr std::size_t hash_length = 60;

bool supported_prefix(std::string_view s) {
	return s.size() >= 7 && s[0] == '$' && s[1] == '2' && (s[2] == 'a' || s[2] == 'b' || s[2] == 'y') && s[3] == '$';
}

// crypt_data は 32 KiB を超えるのでヒープに置く。スレッドごとに別の領域を使うので並行に呼べる。
std::string crypt_once(std::string_view password, std::string_view setting) {
	if (password.find('\0') != std::string_view::npos) throw BcryptError("password must not contain NUL");
	if (!supported_prefix(setting)) throw BcryptError("unsupported bcrypt salt");
	const std::string pw(password);
	const std::string set(setting);
	auto data = std::make_unique<crypt_data>();
	const char* out = crypt_rn(pw.c_str(), set.c_str(), data.get(), static_cast<int>(sizeof(crypt_data)));
	// 失敗は NULL か "*" で始まる文字列 ("*0" / "*1")。
	if (out == nullptr || out[0] == '*') throw BcryptError("invalid bcrypt salt");
	std::string result(out);
	OPENSSL_cleanse(data.get(), sizeof(crypt_data));
	if (result.size() != hash_length) throw BcryptError("unexpected bcrypt output");
	return result;
}

} // namespace

std::string hash(std::string_view password, int rounds) {
	rounds = std::clamp(rounds, 4, 31);
	char salt[CRYPT_GENSALT_OUTPUT_SIZE];
	// rbytes = NULL: libxcrypt が OS の乱数 (getentropy) から 16 バイトを取る。
	if (crypt_gensalt_rn("$2b$", static_cast<unsigned long>(rounds), nullptr, 0, salt, sizeof(salt)) == nullptr) {
		throw BcryptError("cannot generate bcrypt salt");
	}
	return crypt_once(password, salt);
}

std::string hash_with_salt(std::string_view password, std::string_view salt) { return crypt_once(password, salt); }

bool compare(std::string_view password, std::string_view hash) noexcept {
	if (hash.size() != hash_length || !supported_prefix(hash)) return false;
	try {
		const std::string computed = crypt_once(password, hash);
		return CRYPTO_memcmp(computed.data(), hash.data(), hash_length) == 0;
	} catch (...) {
		return false;
	}
}

} // namespace cr::core::bcrypt

// Domain: authentication
// @spec OAuth トークンの集中管理 (個人データ単一情報源) / 保存時暗号化 (encryption at rest)
#pragma once
// secret-box (server/src/lib/crypto/secret-box.ts) — DB に置く機密値 (TOTP 秘密鍵・旧 launch credential 等) の
// 保存時暗号化。AES-256-GCM、形は Node 版と同じ "v1:<iv_b64url>:<tag_b64url>:<ct_b64url>" (iv 12 バイト・tag 16 バイト)。
//
// 鍵 CERNERE_SECRET_KEY は Node 版と同じく 64 桁の hex・base64 (32 バイトになるもの)・ちょうど 32 バイトの生の文字列を受ける。
// Node 版との違い (安全側):
// - 鍵の誤りは起動時に ConfigError (Node 版は最初に使うときに例外)。
// - base64 は正準形 (標準・url) だけを読む (Buffer.from は読めない文字を黙って飛ばす)。
// - 復号で iv が 12 バイト・tag が 16 バイトでなければ誤り (Node 版は短い tag も受けていた)。

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include "core/env.hpp"

namespace cr::core::secret_box {

class SecretBoxError : public std::runtime_error {
public:
	using std::runtime_error::runtime_error;
};

/** 32 バイトの鍵。 */
struct Key {
	std::string bytes;
};

/** 鍵の文字列を読む (decodeKey)。32 バイトにならなければ nullopt。 */
std::optional<Key> decode_key(std::string_view raw);

/** CERNERE_SECRET_KEY を読む。未設定・空なら nullopt、不正なら ConfigError。 */
std::optional<Key> load_key(const EnvSource& env);

/** encryptSecret 相当。 */
std::string encrypt(const Key& key, std::string_view plaintext);

/** decryptSecret 相当。"v1:" で始まらない値は移行前の平文としてそのまま返す。形の誤り・改ざんは SecretBoxError。 */
std::string decrypt(const Key& key, std::string_view stored);

/** "v1:" で始まるか (暗号文か)。 */
bool is_encrypted(std::string_view stored) noexcept;

} // namespace cr::core::secret_box

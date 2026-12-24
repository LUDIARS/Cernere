// Domain: authentication
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 1. 依存の棚卸し (移行前 → 判断) / 移行後の C++ 依存 (閉じた許可リスト)
#pragma once
// bcrypt — server が使う bcryptjs 3.x の hash / compare と同じ結果 (oidc/clients.ts・auth/mfa-settings.ts・
// http/auth-handler.ts。コストは 12)。
//
// 計算は libxcrypt (crypt_rn) に任せ、ここでは自作しない。$2a$ / $2b$ / $2y$ は bcryptjs と 1 文字も違わない
// (UTF-8 のバイト列、72 バイトを超えた分は効かない、非正準な salt 末尾の文字も同じ扱い。tests/core_bcrypt_tests.cpp)。
//
// Node 版との違い (安全側):
// - 版なしの "$2$" は扱わない (compare は false)。bcryptjs の genSalt は "$2b$" しか作らない。
// - NUL を含むパスワードは hash が投げ、compare は false (C の文字列では NUL の後ろが落ちて衝突するため)。
// - 形の違うハッシュは compare が false を返す (bcryptjs は salt の形が違うと例外)。

#include <stdexcept>
#include <string>
#include <string_view>

namespace cr::core::bcrypt {

class BcryptError : public std::runtime_error {
public:
	using std::runtime_error::runtime_error;
};

inline constexpr int default_rounds = 12;

/** bcrypt.hash(password, rounds) 相当。salt は "$2b$" で OS の乱数から作る。rounds は 4..31 に丸める。 */
std::string hash(std::string_view password, int rounds = default_rounds);

/** salt (またはハッシュ全体) を指定して計算する (bcrypt.hashSync(password, salt))。形が違えば BcryptError。 */
std::string hash_with_salt(std::string_view password, std::string_view salt);

/** bcrypt.compare(password, hash) 相当。長さが 60 でない・形が違うハッシュは false。比較は定数時間。 */
bool compare(std::string_view password, std::string_view hash) noexcept;

} // namespace cr::core::bcrypt

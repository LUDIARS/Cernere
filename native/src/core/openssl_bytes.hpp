// Domain: authentication
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 1. 依存の棚卸し (移行前 → 判断) / 移行後の C++ 依存 (閉じた許可リスト)
#pragma once
// std::string のバイト列を OpenSSL の C API へ渡す形にする。型の読み替えと長さの検査をここだけで行う。

#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace cr::core {

/** 読むだけの引数。NUL 終端ではないので、長さと一緒に渡す。 */
[[nodiscard]] inline const unsigned char* openssl_bytes(std::string_view s) noexcept {
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): char と unsigned char のバイト列の読み替え (§C2.5)
	return reinterpret_cast<const unsigned char*>(s.data());
}

/** OpenSSL が書き込む先。書ける長さは s.size() まで。 */
[[nodiscard]] inline unsigned char* openssl_bytes(std::string& s) noexcept {
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): char と unsigned char のバイト列の読み替え (§C2.5)
	return reinterpret_cast<unsigned char*>(s.data());
}

/** 長さを int で受ける API に渡す。int に収まらなければ、切り詰めずに例外で止める。 */
[[nodiscard]] inline int openssl_length(std::string_view s) {
	if (!std::in_range<int>(s.size())) throw std::length_error("Value is too long for OpenSSL");
	return static_cast<int>(s.size());
}

} // namespace cr::core

// Domain: platform-ops
#pragma once
// 文字列から整数への変換 (RULE_CODE_CPP §C2.2)。全部の文字が 1 つの整数であることを確かめる。

#include <charconv>
#include <concepts>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace cr::core {

/** 10 進の整数だけを受ける。空・余りの文字 (前後の空白を含む)・T に収まらない値は nullopt。 */
template <std::integral T>
[[nodiscard]] std::optional<T> parse_integer(std::string_view text) {
	T value{};
	const char* const end = text.data() + text.size();
	const auto result = std::from_chars(text.data(), end, value);
	if (result.ec != std::errc{} || result.ptr != end) return std::nullopt;
	return value;
}

/**
 * 整数であることが前提の値 (DB の整数の列、桁を先に確かめた設定) を読む。
 * 整数でなければ、別の値に化けさせずに例外で止める (値は秘密かもしれないので文言に入れない)。
 */
template <std::integral T>
[[nodiscard]] T require_integer(std::string_view text) {
	const auto value = parse_integer<T>(text);
	if (!value) throw std::runtime_error("Expected an integer value");
	return *value;
}

} // namespace cr::core

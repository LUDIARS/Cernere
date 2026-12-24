// Domain: websocket-transport
// @spec WebSocket プロトコル / 共通メッセージ型
// core/ws_protocol の fuzz の入口 (RULE_CODE_CPP §C3.8)。利用者から届く 2 つの読み取りに同じ入力を渡す。
// 入力をそのまま libFuzzer へ渡すほか、CTest の fuzz_corpus_ws_protocol が corpus/ の全件を流す。

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

#include "core/ws_protocol.hpp"

namespace {

namespace ws = cr::core::ws;

constexpr std::size_t kMaxMessageBytes = 4096;

void require(bool holds, const char* what) {
	if (!holds) throw std::logic_error(what);
}

void check_auth_protocol(std::string_view header) {
	const auto parsed = ws::parse_auth_protocol(header);
	require(parsed.echo.has_value() == !parsed.creds.empty(), "echo は、資格情報を読めたときだけ返す");
	if (parsed.echo) require(parsed.creds.contains(*parsed.echo), "echo は、読めた資格情報のスキーム");
	for (const auto& [scheme, value] : parsed.creds) {
		require(scheme == "bearer" || scheme == "session" || scheme == "ticket", "知らないスキームは読まない");
		require(!value.empty(), "空の値は読まない");
	}
}

void check_client_message(std::string_view text) {
	const auto message = ws::parse_client_message(text, kMaxMessageBytes);
	if (!message) return;
	require(text.size() <= kMaxMessageBytes, "上限を超えるものは読まない");
	require(message->type == ws::ClientMessage::Type::relay || message->target.id.empty(), "宛先は relay だけが持つ");
}

} // namespace

/** 例外は落ちたのと同じに扱う (§C5.2)。 */
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
	const std::string input(data, data + size);
	check_auth_protocol(input);
	check_client_message(input);
	return 0;
}

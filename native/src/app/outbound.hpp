// Domain: platform-ops
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 1. 依存の棚卸し (移行前 → 判断) / C++ 化の方針 (2026-12-13 に決定)
#pragma once
// 決まった外部のサービスへの HTTPS (OAuth の事業者・JWKS・Cloudflare)。
//
// 宛先は必ずコードか管理者の設定から決め、利用者の入力や token の中身では選ばない。
// 転送 (3xx) には従わず、証明書を検証し、時間と応答の大きさに上限を持つ。
// 実体は Portus (app/outbound.cpp)。テストは関数を差し替える。

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lapilli/json.hpp"
#include "lapilli/text.hpp"

namespace cr::app {

struct OutboundRequest {
	std::string method = "GET";
	std::string url;
	std::vector<std::pair<std::string, std::string>> headers{};
	std::string body{};
	int timeout_ms = 10'000;
	std::size_t max_response_bytes = 1024 * 1024;
};

struct OutboundResponse {
	int status = 0;
	std::vector<std::pair<std::string, std::string>> headers{};
	std::string body{};

	[[nodiscard]] bool ok() const { return status >= 200 && status < 300; }
	/** 最初の値。無ければ空。 */
	[[nodiscard]] std::string header(std::string_view name) const {
		for (const auto& [key, value] : headers) {
			if (lapilli::text::ascii_iequals(key, name)) return value;
		}
		return {};
	}
	/** 本文の JSON。読めなければ nullopt。 */
	[[nodiscard]] std::optional<lapilli::json::Json> json() const { return lapilli::json::try_parse(body); }
};

/** 1 往復する。通信の失敗・時間切れ・転送の応答は例外。thread-safe であること。 */
using Outbound = std::function<OutboundResponse(const OutboundRequest&)>;

/** Portus の HTTPS クライアント。 */
Outbound make_outbound();
/** 同じ PC の口 (http の 127.0.0.1・localhost・[::1]) だけへ送る。 */
Outbound make_loopback_outbound();

} // namespace cr::app

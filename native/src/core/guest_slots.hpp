// Domain: websocket-transport
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 4. 安全の対応表 (既存の防御 → C++)
#pragma once
// 未認証ゲスト WS の同時接続の上限 (server/src/ws/guest-limits.ts)。スレッド安全。

#include <chrono>
#include <cstddef>
#include <map>
#include <mutex>
#include <string>

namespace cr::core {

struct GuestLimits {
	std::size_t per_source = 20;
	std::size_t total = 2000;
	std::chrono::milliseconds lifetime{5 * 60 * 1000};
	/** 未昇格ゲストの 1 メッセージの上限 (GUEST_MAX_MESSAGE_BYTES)。 */
	std::size_t max_message_bytes = 16 * 1024;
};

// Thread-safety: thread-safe。
class GuestSlots {
public:
	explicit GuestSlots(GuestLimits limits = {}) : limits_(limits) {}
	/** 枠を 1 つ取る。取れなければ false (呼び出し側は 429 で upgrade を断る)。 */
	bool acquire(const std::string& source);
	/** 枠を返す。閉じたとき・昇格したときに 1 回だけ。 */
	void release(const std::string& source);
	[[nodiscard]] std::size_t size() const;
	[[nodiscard]] const GuestLimits& limits() const { return limits_; }

private:
	GuestLimits limits_;
	mutable std::mutex mu_;
	std::map<std::string, std::size_t> by_source_;
	std::size_t count_ = 0;
};

} // namespace cr::core

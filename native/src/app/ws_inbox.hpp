// Domain: websocket-transport
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 3. 外から届く受け口の一覧 (移植の単位) / 3.2 WS
#pragma once
// 接続 1 本ごとの処理待ち行列 (ws_server の WsChannel が使う)。
// worker が 1 つずつ動かすための順番待ちと、受信メッセージの上限だけを受け持つ。ソケットには触らない。
// Thread-safety: thread-safe (push は strand と worker のどちらからでも、take は drain 中の worker 1 つから呼ぶ)。

#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>

namespace cr::app {

class WsInbox {
public:
	enum class Push {
		queued,      // 並べた。drain はすでに動いている。
		start_drain, // 並べた。呼び出し側が drain を 1 つ起動する。
		rejected,    // 受信メッセージが上限を超えた。並べていない (呼び出し側が接続を閉じる)。
	};

	explicit WsInbox(std::size_t max_pending) : max_pending_(max_pending) {}

	/**
	 * counts = true は相手から届いたメッセージ。上限を超えたら rejected を返し、それ以後の counts = true も
	 * 並べない (途中を抜かして続きだけ処理しない)。
	 * counts = false (開いたとき・閉じたときの後始末) は上限に関係なく必ず並び、drain が止まっていれば
	 * start_drain を返す。上限を超えた後でも同じ。
	 */
	[[nodiscard]] Push push(std::function<void()> task, bool counts);

	/** 次の 1 つを取り出す。空なら drain が終わったことを記録して nullopt を返す。 */
	[[nodiscard]] std::optional<std::function<void()>> take();

private:
	struct Task {
		std::function<void()> fn;
		bool counts = false;
	};

	const std::size_t max_pending_;
	std::mutex mu_;
	std::deque<Task> tasks_;
	std::size_t pending_ = 0;
	bool draining_ = false;
	bool overflowed_ = false;
};

} // namespace cr::app

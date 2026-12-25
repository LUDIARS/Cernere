// Domain: websocket-transport
// @spec WebSocket プロトコル / ping/pong タイムアウト
#pragma once
// WebSocket の 1 接続の共通部分 (/auth と /ws/project)。app/ の外からは使わない。
//
// 読み書きは Lapilli の WebSocket が受け持つ。受信・イベントは接続ごとの待ち行列で worker が 1 つずつ処理する。
// 派生クラスは on_open_task / handle_text / on_close_task (どれも worker) とタイマーを持つ。
// タイマーは worker の上の接続ごとの strand で動かす (timer_executor)。
// Thread-safety: thread-safe (open は 1 回だけ呼ぶ。close_with / send / on_strand / enqueue はどのスレッドからでも呼べる。
// socket_ は socket_mu_ で守り、closed_ / opened_ は atomic)。

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include <boost/asio/io_context.hpp>
#include <boost/asio/strand.hpp>

#include "app/http_reply.hpp"
#include "app/ws_inbox.hpp"
#include "app/ws_server_impl.hpp"
#include "lapilli/http/server.hpp"
#include "lapilli/http/websocket.hpp"

namespace cr::app::front {

class WsChannel : public std::enable_shared_from_this<WsChannel> {
public:
	/** 1 メッセージの上限を受け取る (接続を開くのは open)。 */
	WsChannel(std::shared_ptr<WsServer::Impl> server, std::size_t max_message_bytes);
	WsChannel(const WsChannel&) = delete;
	WsChannel& operator=(const WsChannel&) = delete;
	virtual ~WsChannel();

	/** upgrade の要求に応えて接続を開く。echo_protocol があれば Sec-WebSocket-Protocol に返す。 */
	void open(const lapilli::http::Responder& responder, std::optional<std::string> echo_protocol);

	/** どのスレッドからでも呼べる。書き込み待ちを送り終えてから閉じる。 */
	void close_with(int code, const std::string& reason);

protected:
	/** 接続が開いた (worker)。 */
	virtual void on_open_task() = 0;
	/** 1 メッセージ (worker)。 */
	virtual void handle_text(const std::string& text) = 0;
	/** 閉じた後始末 (worker、1 回だけ)。 */
	virtual void on_close_task() = 0;
	/** 開かずに終わった (止める途中・握手の失敗)。 */
	virtual void on_not_opened() {}
	/** タイマーを止める。タイマーの strand。 */
	virtual void cancel_timers() {}
	/** 何も届かないまま切るまでの時間 (経路ごとに変えられる)。 */
	[[nodiscard]] virtual std::chrono::seconds idle_timeout() const { return server_->limits.ws_idle_timeout; }

	template <class T>
	std::shared_ptr<T> self_as() {
		return std::static_pointer_cast<T>(shared_from_this());
	}

	/** 接続ごとの処理待ち行列に並べる (worker で 1 つずつ)。counts = true は相手から届いたメッセージ。 */
	void enqueue(std::function<void()> task, bool counts);

	/** 送信 (どのスレッドからでも。並べた順に書く)。閉じた後・close_with の後は捨てる。 */
	void send(const Json& message);
	/** 組み立て済みの JSON を、そのまま送る。 */
	void send_text(std::string message);

	/** タイマーの strand の上で動かす (タイマーの設定など)。 */
	void on_strand(std::function<void()> fn);

	/** タイマーを載せる executor (worker の上の、この接続の strand)。 */
	[[nodiscard]] const boost::asio::strand<boost::asio::io_context::executor_type>& timer_executor() const { return timers_; }

	std::shared_ptr<WsServer::Impl> server_;
	std::atomic<bool> closed_{false};

private:
	// サーバを止めるとき: close frame を送らずに切る (後始末は on_closed が行う)。
	void abort();
	void drain();
	/** 接続が終わった (Lapilli の on_close、I/O スレッド)。 */
	void on_closed();
	[[nodiscard]] lapilli::http::WebSocket socket();

	ConnectionSlot slot_;
	std::size_t max_message_bytes_;
	boost::asio::strand<boost::asio::io_context::executor_type> timers_;
	std::mutex socket_mu_;
	lapilli::http::WebSocket socket_;
	std::atomic<bool> opened_{false};
	std::uint64_t live_id_ = 0;
	WsInbox inbox_;
};

} // namespace cr::app::front

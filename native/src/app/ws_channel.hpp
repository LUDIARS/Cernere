#pragma once
// WebSocket の 1 接続の共通部分 (/auth と /ws/project)。app/ の外からは使わない。
//
// 受信・イベントは接続ごとの待ち行列で worker が 1 つずつ処理し、書き込みは接続の strand で行う。
// 派生クラスは on_open_task / handle_text / on_close_task (どれも worker) とタイマーを持つ。
// Thread-safety: thread-compatible (accept と private の関数は接続の strand の中だけで呼ぶ。
// close_with / send / on_strand / enqueue はどのスレッドからでも呼べる。closed_ は atomic)。

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/websocket/rfc6455.hpp>
#include <boost/beast/websocket/stream.hpp>

#include "app/http_reply.hpp"
#include "app/ws_inbox.hpp"
#include "app/ws_server_impl.hpp"

namespace cr::app::front {

class WsChannel : public std::enable_shared_from_this<WsChannel> {
public:
	WsChannel(std::shared_ptr<WsServer::Impl> server, std::unique_ptr<ConnectionSlot> slot, boost::beast::tcp_stream&& stream,
	          std::size_t max_message_bytes);
	WsChannel(const WsChannel&) = delete;
	WsChannel& operator=(const WsChannel&) = delete;
	virtual ~WsChannel();

	/** upgrade の要求に応えて接続を開く。echo_protocol があれば Sec-WebSocket-Protocol に返す。 */
	void accept(Request req, std::optional<std::string> echo_protocol);

	/** どのスレッドからでも呼べる。書き込み待ちを送り終えてから閉じる。 */
	void close_with(int code, const std::string& reason);

protected:
	/** 接続が開いた (worker)。 */
	virtual void on_open_task() = 0;
	/** 1 メッセージ (worker)。 */
	virtual void handle_text(const std::string& text) = 0;
	/** 閉じた後始末 (worker、1 回だけ)。 */
	virtual void on_close_task() = 0;
	/** 開かずに終わった (止める途中・握手の失敗)。strand。 */
	virtual void on_not_opened() {}
	/** タイマーを止める。strand。 */
	virtual void cancel_timers() {}

	template <class T>
	std::shared_ptr<T> self_as() {
		return std::static_pointer_cast<T>(shared_from_this());
	}

	/** 接続ごとの処理待ち行列に並べる (worker で 1 つずつ)。counts = true は相手から届いたメッセージ。 */
	void enqueue(std::function<void()> task, bool counts);

	/** 送信 (worker から呼ぶ。strand に移して書き込み待ち行列へ)。 */
	void send(const Json& message);

	/** strand の上で動かす (タイマーの設定など)。 */
	void on_strand(std::function<void()> fn);

	std::shared_ptr<WsServer::Impl> server_;
	std::unique_ptr<ConnectionSlot> slot_;
	boost::beast::websocket::stream<boost::beast::tcp_stream> ws_;
	std::atomic<bool> closed_{false};
	// strand の中だけで触る。
	bool closing_ = false;
	boost::beast::websocket::close_reason close_reason_;

private:
	// サーバを止めるとき: ソケットを閉じ、待ち中の読み書き・タイマーを終わらせる (後始末は on_closed が行う)。
	void abort();
	void drain();
	void do_write();
	void on_write(boost::beast::error_code ec, std::size_t bytes);
	void do_close();
	void on_accept(boost::beast::error_code ec);
	void do_read();
	void on_read(boost::beast::error_code ec, std::size_t bytes);
	void on_closed();

	std::size_t max_message_bytes_;
	boost::beast::flat_buffer read_buffer_;
	std::deque<std::shared_ptr<std::string>> write_queue_;
	std::uint64_t live_id_ = 0;
	WsInbox inbox_;
};

} // namespace cr::app::front

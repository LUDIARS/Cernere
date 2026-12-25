// Domain: websocket-transport
// @spec WebSocket プロトコル / ping/pong タイムアウト
#include "app/ws_channel.hpp"

#include <chrono>
#include <exception>
#include <utility>

#include <boost/asio/post.hpp>

#include "core/log.hpp"

namespace cr::app::front {

namespace asio = boost::asio;

WsChannel::WsChannel(std::shared_ptr<WsServer::Impl> server, std::size_t max_message_bytes)
    : server_(std::move(server)), slot_(server_), max_message_bytes_(max_message_bytes), timers_(asio::make_strand(server_->workers)),
      inbox_(server_->limits.ws_max_pending) {}

WsChannel::~WsChannel() {
	if (live_id_ != 0) server_->untrack(live_id_);
}

void WsChannel::open(const lapilli::http::Responder& responder, std::optional<std::string> echo_protocol) {
	if (server_->stopping.load()) {
		on_not_opened();
		responder.send(text_response(503, "Service unavailable"));
		return;
	}
	live_id_ = server_->track([weak = weak_from_this()] {
		if (auto self = weak.lock()) self->abort();
	});
	lapilli::http::WebSocketOptions options;
	options.limits.max_message_bytes = max_message_bytes_;
	options.limits.max_queued_bytes = server_->limits.ws_max_queued_bytes;
	options.limits.handshake_timeout = std::chrono::seconds(30);
	options.limits.idle_timeout = idle_timeout();
	// 値を含む生ヘッダは返さず、認識したスキーム名だけを echo する (app.ts と同じ)。
	options.subprotocol = std::move(echo_protocol);
	auto self = shared_from_this();
	lapilli::http::WebSocketEvents events;
	events.on_open = [self] {
		self->opened_.store(true);
		self->enqueue([self] { self->on_open_task(); }, false);
	};
	events.on_message = [self](std::string&& text) {
		self->enqueue([self, text = std::move(text)] { self->handle_text(text); }, true);
	};
	events.on_close = [self] { self->on_closed(); };
	bool accepted = false;
	{
		// イベントは別のスレッドですぐ動き得る。socket() が代入の前の空のハンドルを見ないよう、代入まで握る。
		std::lock_guard lock(socket_mu_);
		socket_ = responder.upgrade(std::move(options), std::move(events));
		accepted = static_cast<bool>(socket_);
	}
	// 断られた (応答済み・止める途中) ときはイベントが 1 つも来ない。
	if (!accepted && !closed_.exchange(true)) on_not_opened();
}

lapilli::http::WebSocket WsChannel::socket() {
	std::lock_guard lock(socket_mu_);
	return socket_;
}

void WsChannel::close_with(int code, const std::string& reason) { socket().close(code, reason); }

void WsChannel::enqueue(std::function<void()> task, bool counts) {
	switch (inbox_.push(std::move(task), counts)) {
	case WsInbox::Push::rejected:
		close_with(1008, "Too many pending messages");
		return;
	case WsInbox::Push::start_drain:
		asio::post(server_->pool(), [self = shared_from_this()] { self->drain(); });
		return;
	case WsInbox::Push::queued:
		return;
	}
}

void WsChannel::send(const Json& message) { send_text(lapilli::json::stringify(message)); }

void WsChannel::send_text(std::string message) {
	if (closed_.load()) return;
	socket().send(std::move(message));
}

void WsChannel::on_strand(std::function<void()> fn) { asio::post(timers_, std::move(fn)); }

void WsChannel::abort() { socket().abort(); }

void WsChannel::drain() {
	while (auto task = inbox_.take()) {
		try {
			(*task)();
		} catch (const std::exception& e) {
			core::log::error(std::string("[ws] task failed: ") + e.what());
		}
	}
}

void WsChannel::on_closed() {
	if (closed_.exchange(true)) return;
	auto self = shared_from_this();
	on_strand([self] { self->cancel_timers(); });
	// 握手が済まずに終わった接続は開いていない (on_open_task が動いていない) ので、後始末も開かなかった側で行う。
	if (!opened_.load()) {
		on_not_opened();
		return;
	}
	enqueue([self] { self->on_close_task(); }, false);
}

} // namespace cr::app::front

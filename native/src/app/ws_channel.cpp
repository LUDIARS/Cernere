#include "app/ws_channel.hpp"

#include <chrono>
#include <exception>
#include <utility>

#include <boost/asio/buffer.hpp>
#include <boost/asio/post.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>

namespace cr::app::front {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;

WsChannel::WsChannel(std::shared_ptr<WsServer::Impl> server, std::unique_ptr<ConnectionSlot> slot, beast::tcp_stream&& stream,
                     std::size_t max_message_bytes)
    : server_(std::move(server)), slot_(std::move(slot)), ws_(std::move(stream)), max_message_bytes_(max_message_bytes),
      inbox_(server_->limits.ws_max_pending) {}

WsChannel::~WsChannel() {
	if (live_id_ != 0) server_->untrack(live_id_);
}

void WsChannel::accept(Request req, std::optional<std::string> echo_protocol) {
	live_id_ = server_->track([weak = weak_from_this()] {
		if (auto self = weak.lock()) self->abort();
	});
	if (server_->stopping.load()) {
		on_not_opened();
		beast::error_code ignored;
		beast::get_lowest_layer(ws_).socket().close(ignored);
		return;
	}
	beast::get_lowest_layer(ws_).expires_never();
	websocket::stream_base::timeout timeouts{};
	timeouts.handshake_timeout = std::chrono::seconds(30);
	timeouts.idle_timeout = server_->limits.ws_idle_timeout;
	timeouts.keep_alive_pings = false;
	ws_.set_option(timeouts);
	ws_.set_option(websocket::stream_base::decorator([echo = std::move(echo_protocol)](websocket::response_type& res) {
		// 値を含む生ヘッダは返さず、認識したスキーム名だけを echo する (app.ts と同じ)。
		if (echo) res.set(http::field::sec_websocket_protocol, *echo);
	}));
	ws_.read_message_max(max_message_bytes_);
	ws_.text(true);
	ws_.async_accept(req, beast::bind_front_handler(&WsChannel::on_accept, shared_from_this()));
}

void WsChannel::close_with(int code, const std::string& reason) {
	auto self = shared_from_this();
	asio::post(ws_.get_executor(), [self, code, reason] {
		if (self->closed_.load() || self->closing_) return;
		self->closing_ = true;
		self->close_reason_ = websocket::close_reason(static_cast<websocket::close_code>(code), reason);
		if (self->write_queue_.empty()) self->do_close();
	});
}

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

void WsChannel::send(const Json& message) {
	auto text = std::make_shared<std::string>(lapilli::json::stringify(message));
	auto self = shared_from_this();
	asio::post(ws_.get_executor(), [self, text] {
		if (self->closed_.load() || self->closing_) return;
		self->write_queue_.push_back(text);
		if (self->write_queue_.size() == 1) self->do_write();
	});
}

void WsChannel::on_strand(std::function<void()> fn) { asio::post(ws_.get_executor(), std::move(fn)); }

void WsChannel::abort() {
	asio::post(ws_.get_executor(), [self = shared_from_this()] {
		beast::error_code ignored;
		beast::get_lowest_layer(self->ws_).socket().close(ignored);
		self->cancel_timers();
	});
}

void WsChannel::drain() {
	while (auto task = inbox_.take()) {
		try {
			(*task)();
		} catch (const std::exception& e) {
			log_line(std::string("[ws] task failed: ") + e.what());
		}
	}
}

void WsChannel::do_write() {
	ws_.async_write(asio::buffer(*write_queue_.front()), beast::bind_front_handler(&WsChannel::on_write, shared_from_this()));
}

void WsChannel::on_write(beast::error_code ec, std::size_t) {
	if (ec) return on_closed();
	write_queue_.pop_front();
	if (!write_queue_.empty()) return do_write();
	if (closing_) do_close();
}

void WsChannel::do_close() {
	ws_.async_close(close_reason_, [self = shared_from_this()](beast::error_code) { self->on_closed(); });
}

void WsChannel::on_accept(beast::error_code ec) {
	if (ec) return on_not_opened();
	auto self = shared_from_this();
	enqueue([self] { self->on_open_task(); }, false);
	do_read();
}

void WsChannel::do_read() {
	ws_.async_read(read_buffer_, beast::bind_front_handler(&WsChannel::on_read, shared_from_this()));
}

void WsChannel::on_read(beast::error_code ec, std::size_t) {
	if (ec) {
		// message too big は 1009 で閉じる (uWS の maxPayloadLength と同じ扱い)。
		if (ec == websocket::error::message_too_big && !closing_) {
			closing_ = true;
			close_reason_ = websocket::close_reason(websocket::close_code::too_big, "Message too large");
			if (write_queue_.empty()) do_close();
			return;
		}
		return on_closed();
	}
	auto text = beast::buffers_to_string(read_buffer_.data());
	read_buffer_.consume(read_buffer_.size());
	auto self = shared_from_this();
	enqueue([self, text = std::move(text)] { self->handle_text(text); }, true);
	do_read();
}

void WsChannel::on_closed() {
	if (closed_.exchange(true)) return;
	cancel_timers();
	write_queue_.clear();
	auto self = shared_from_this();
	enqueue([self] { self->on_close_task(); }, false);
}

} // namespace cr::app::front

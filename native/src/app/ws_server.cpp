#include "app/composite.hpp"
#include "lapilli/text.hpp"
#include "app/ws_server.hpp"

#include <array>
#include <atomic>
#include <deque>
#include <functional>
#include <iostream>
#include <mutex>
#include <unordered_map>
#include <optional>
#include <thread>

#include <boost/asio/bind_executor.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/v6_only.hpp>
#include <openssl/crypto.h>
#include <boost/asio/post.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>

#include "app/auth_http.hpp"
#include "app/project_dispatch.hpp"
#include "core/client_ip.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"
#include "core/ws_protocol.hpp"
#include "lapilli/url.hpp"

namespace cr::app {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;

namespace {

using Request = http::request<http::string_body>;
using Response = http::response<http::string_body>;

Response json_response(const Config& config, http::status status, const Json& body, unsigned version, bool keep_alive) {
	Response res{status, version};
	res.set(http::field::content_type, "application/json");
	res.set(http::field::access_control_allow_origin, config.frontend_url);
	res.set(http::field::access_control_allow_credentials, "true");
	res.keep_alive(keep_alive);
	res.body() = lapilli::json::stringify(body);
	res.prepare_payload();
	return res;
}

Response text_response(http::status status, std::string body, unsigned version) {
	Response res{status, version};
	res.set(http::field::content_type, "text/plain");
	res.keep_alive(false);
	res.body() = std::move(body);
	res.prepare_payload();
	return res;
}

std::string peer_address(const tcp::socket& socket) {
	boost::system::error_code ec;
	const auto ep = socket.remote_endpoint(ec);
	return ec ? std::string() : ep.address().to_string();
}

void log_line(const std::string& line) {
	// 1 行ずつ書く (複数スレッドの行が混ざらないよう 1 回の書き込みで)。
	std::cout << (line + "\n") << std::flush;
}

} // namespace

// ── 共有の状態 ───────────────────────────────────────────────

struct WsServer::Impl : std::enable_shared_from_this<WsServer::Impl> {
	Impl(ServerDeps d, ServerLimits l) : deps(d), limits(l), guests(l.guest) {}

	ServerDeps deps;
	ServerLimits limits;
	asio::io_context ioc;
	std::optional<asio::executor_work_guard<asio::io_context::executor_type>> guard;
	// 仕事 (DB / Redis を待つ処理) 用。thread_pool ではなく自前のスレッドにして、
	// 終わるときに OpenSSL のスレッドごとの状態を解放する (OPENSSL_thread_stop)。
	asio::io_context workers;
	std::optional<asio::executor_work_guard<asio::io_context::executor_type>> workers_guard;
	std::vector<std::thread> worker_threads;
	std::vector<std::thread> threads;
	std::vector<std::shared_ptr<tcp::acceptor>> acceptors;
	core::GuestSlots guests;
	std::atomic<std::size_t> connections{0};
	std::atomic<bool> stopping{false};

	// 止めるときに切る接続の一覧 (HTTP / WS)。値はその接続のソケットを自分の executor で閉じる関数。
	// 閉じないまま io_context を止めると、待ち中の handler → 接続 → Impl → io_context の循環で残る。
	std::mutex live_mu;
	std::uint64_t next_live_id = 0;
	std::unordered_map<std::uint64_t, std::function<void()>> live;

	std::uint64_t track(std::function<void()> abort) {
		std::lock_guard lock(live_mu);
		const auto id = ++next_live_id;
		live.emplace(id, std::move(abort));
		return id;
	}
	void untrack(std::uint64_t id) {
		std::lock_guard lock(live_mu);
		live.erase(id);
	}
	void abort_all() {
		std::vector<std::function<void()>> aborts;
		{
			std::lock_guard lock(live_mu);
			for (auto& [id, fn] : live) aborts.push_back(fn);
		}
		for (auto& fn : aborts) fn();
	}

	void do_accept(const std::shared_ptr<tcp::acceptor>& acceptor);
	asio::io_context& pool() { return workers; }
};

namespace {

// 接続数の数え上げ (HTTP / WS どちらでも 1 本)。
struct ConnectionSlot {
	std::shared_ptr<WsServer::Impl> server;
	explicit ConnectionSlot(std::shared_ptr<WsServer::Impl> s) : server(std::move(s)) {}
	ConnectionSlot(const ConnectionSlot&) = delete;
	ConnectionSlot& operator=(const ConnectionSlot&) = delete;
	~ConnectionSlot() { server->connections.fetch_sub(1); }
};

// ── WebSocket の 1 接続の共通部分 (/auth と /ws/project) ─────────
//
// 受信・イベントは接続ごとの待ち行列で worker が 1 つずつ処理し、書き込みは接続の strand で行う。
// 派生クラスは on_open_task / handle_text / on_close_task (どれも worker) とタイマーを持つ。

class WsChannel : public std::enable_shared_from_this<WsChannel> {
public:
	WsChannel(std::shared_ptr<WsServer::Impl> server, std::unique_ptr<ConnectionSlot> slot, beast::tcp_stream&& stream,
	          std::size_t max_message_bytes)
	    : server_(std::move(server)), slot_(std::move(slot)), ws_(std::move(stream)), max_message_bytes_(max_message_bytes) {}
	WsChannel(const WsChannel&) = delete;
	WsChannel& operator=(const WsChannel&) = delete;
	virtual ~WsChannel() {
		if (live_id_ != 0) server_->untrack(live_id_);
	}

	void accept(Request req, std::optional<std::string> echo_protocol) {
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
		timeouts.idle_timeout = idle_timeout();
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

	/** どのスレッドからでも呼べる。書き込み待ちを送り終えてから閉じる。 */
	void close_with(int code, const std::string& reason) {
		auto self = shared_from_this();
		asio::post(ws_.get_executor(), [self, code, reason] {
			if (self->closed_.load() || self->closing_) return;
			self->closing_ = true;
			self->close_reason_ = websocket::close_reason(static_cast<websocket::close_code>(code), reason);
			if (self->write_queue_.empty()) self->do_close();
		});
	}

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
	virtual std::chrono::seconds idle_timeout() const { return server_->limits.ws_idle_timeout; }

	template <class T>
	std::shared_ptr<T> self_as() {
		return std::static_pointer_cast<T>(shared_from_this());
	}

	// ── 接続ごとの処理待ち行列 (worker で 1 つずつ) ──
	void enqueue(std::function<void()> task, bool counts) {
		bool start = false;
		{
			std::lock_guard lock(inbox_mu_);
			if (counts && pending_messages_ >= server_->limits.ws_max_pending) {
				overflow_ = true;
			} else {
				if (counts) ++pending_messages_;
				inbox_.push_back({std::move(task), counts});
				if (!draining_) {
					draining_ = true;
					start = true;
				}
			}
		}
		if (overflow_) {
			close_with(1008, "Too many pending messages");
			return;
		}
		if (start) asio::post(server_->pool(), [self = shared_from_this()] { self->drain(); });
	}

	// ── 送信 (worker から呼ぶ。strand に移して書き込み待ち行列へ) ──
	void send(const Json& message) {
		auto text = std::make_shared<std::string>(lapilli::json::stringify(message));
		auto self = shared_from_this();
		asio::post(ws_.get_executor(), [self, text] {
			if (self->closed_.load() || self->closing_) return;
			self->write_queue_.push_back(text);
			if (self->write_queue_.size() == 1) self->do_write();
		});
	}

	/** strand の上で動かす (タイマーの設定など)。 */
	void on_strand(std::function<void()> fn) { asio::post(ws_.get_executor(), std::move(fn)); }

	std::shared_ptr<WsServer::Impl> server_;
	std::unique_ptr<ConnectionSlot> slot_;
	websocket::stream<beast::tcp_stream> ws_;
	std::atomic<bool> closed_{false};
	// strand の中だけで触る。
	bool closing_ = false;
	websocket::close_reason close_reason_;

private:
	// サーバを止めるとき: ソケットを閉じ、待ち中の読み書き・タイマーを終わらせる (後始末は on_closed が行う)。
	void abort() {
		asio::post(ws_.get_executor(), [self = shared_from_this()] {
			beast::error_code ignored;
			beast::get_lowest_layer(self->ws_).socket().close(ignored);
			self->cancel_timers();
		});
	}

	void drain() {
		for (;;) {
			Task task;
			{
				std::lock_guard lock(inbox_mu_);
				if (inbox_.empty()) {
					draining_ = false;
					return;
				}
				task = std::move(inbox_.front());
				inbox_.pop_front();
				if (task.counts) --pending_messages_;
			}
			try {
				task.fn();
			} catch (const std::exception& e) {
				log_line(std::string("[ws] task failed: ") + e.what());
			}
		}
	}

	void do_write() {
		ws_.async_write(asio::buffer(*write_queue_.front()), beast::bind_front_handler(&WsChannel::on_write, shared_from_this()));
	}

	void on_write(beast::error_code ec, std::size_t) {
		if (ec) return on_closed();
		write_queue_.pop_front();
		if (!write_queue_.empty()) return do_write();
		if (closing_) do_close();
	}

	void do_close() {
		ws_.async_close(close_reason_, [self = shared_from_this()](beast::error_code) { self->on_closed(); });
	}

	void on_accept(beast::error_code ec) {
		if (ec) return on_not_opened();
		auto self = shared_from_this();
		enqueue([self] { self->on_open_task(); }, false);
		do_read();
	}

	void do_read() {
		ws_.async_read(read_buffer_, beast::bind_front_handler(&WsChannel::on_read, shared_from_this()));
	}

	void on_read(beast::error_code ec, std::size_t) {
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

	void on_closed() {
		if (closed_.exchange(true)) return;
		cancel_timers();
		write_queue_.clear();
		auto self = shared_from_this();
		enqueue([self] { self->on_close_task(); }, false);
	}

	struct Task {
		std::function<void()> fn;
		bool counts = false;
	};

	std::size_t max_message_bytes_;
	beast::flat_buffer read_buffer_;
	std::deque<std::shared_ptr<std::string>> write_queue_;
	std::uint64_t live_id_ = 0;
	std::mutex inbox_mu_;
	std::deque<Task> inbox_;
	std::size_t pending_messages_ = 0;
	bool draining_ = false;
	std::atomic<bool> overflow_{false};
};

// ── /auth WebSocket の 1 接続 ─────────────────────────────────

class WsSession final : public WsChannel, public SessionSink {
public:
	struct Identity {
		std::string user_id;
		std::string session_id;
		bool is_guest = false;
		std::optional<std::string> guest_source; // ゲスト枠を取った接続元 (閉じる・昇格で返す)
		std::optional<std::string> ip;
	};

	WsSession(std::shared_ptr<WsServer::Impl> server, std::unique_ptr<ConnectionSlot> slot, beast::tcp_stream&& stream,
	          Identity identity)
	    : WsChannel(server, std::move(slot), std::move(stream), server->limits.ws_max_message_bytes),
	      ping_timer_(ws_.get_executor()), guest_timer_(ws_.get_executor()), id_(std::move(identity)) {}

	// SessionSink: 他のセッションからのイベント (relay など)。届ける直前にセッションを再検証する。
	void deliver(Json message) override {
		auto self = self_as<WsSession>();
		enqueue([self, message = std::move(message)]() mutable {
			if (self->closed_.load()) return;
			try {
				const auto session = self->server_->deps.sessions.get_session(self->id_.session_id);
				if (self->closed_.load()) return;
				if (!session || session->user_id != self->id_.user_id) {
					self->close(1008, "Session revoked");
					return;
				}
				self->send(message);
			} catch (const std::exception&) {
				// 認可を確かめられないときは届けない (session-registry.ts と同じ)。
			}
		}, false);
	}

	void close(int code, const std::string& reason) override { close_with(code, reason); }

private:
	void on_not_opened() override {
		// 開かなかったゲストの枠は返す。
		if (id_.guest_source) server_->guests.release(*id_.guest_source);
	}

	void cancel_timers() override {
		ping_timer_.cancel();
		guest_timer_.cancel();
	}

	void on_open_task() override {
		if (id_.is_guest) {
			send(core::ws::guest_connected_message(id_.session_id));
			auto self = self_as<WsSession>();
			on_strand([self] {
				self->guest_timer_.expires_after(self->server_->limits.guest.lifetime);
				self->guest_timer_.async_wait([self](beast::error_code ec) {
					if (ec) return;
					if (!self->closed_.load() && self->id_.is_guest && !self->promoted_) self->close(1008, "Guest session expired");
				});
			});
			return;
		}
		server_->deps.registry.register_session(id_.session_id, id_.user_id, self_as<WsSession>());
		UserFullState state;
		state.user_id = id_.user_id;
		state.session_id = id_.session_id;
		state.last_ping_at = static_cast<double>(core::now_ms() / 1000);
		try {
			server_->deps.sessions.set_user_state(state);
		} catch (const std::exception& e) {
			log_line(std::string("[ws] set_user_state failed: ") + e.what());
		}
		send(core::ws::connected_message(id_.session_id, state.to_json()));
		log_line("[ws] connect user=" + id_.user_id + " sid=" + id_.session_id);
		auto self = self_as<WsSession>();
		on_strand([self] { self->arm_ping(); });
	}

	void arm_ping() {
		if (closed_.load()) return;
		ping_timer_.expires_after(server_->limits.ping_interval);
		ping_timer_.async_wait([self = self_as<WsSession>()](beast::error_code ec) {
			if (ec || self->closed_.load()) return;
			self->enqueue([self] {
				try {
					if (self->session_is_active()) self->send(core::ws::ping_message(core::now_ms() / 1000));
				} catch (const std::exception&) {
					// 認可・状態の読み取りに失敗したときは ping を送らない (handler.ts と同じ)。
				}
			}, false);
			self->arm_ping();
		});
	}

	/** sessionIsActive: Redis のセッションが同じ利用者のものか。違えば削除して 1008。DB 障害は投げる。 */
	bool session_is_active() {
		const auto session = server_->deps.sessions.get_session(id_.session_id);
		if (closed_.load()) return false;
		if (session && session->user_id == id_.user_id) return true;
		server_->deps.sessions.delete_session(id_.session_id);
		if (!closed_.load()) close(1008, "Session revoked");
		return false;
	}

	void on_close_task() override {
		if (id_.guest_source) {
			server_->guests.release(*id_.guest_source);
			id_.guest_source.reset();
		}
		if (id_.is_guest && !promoted_) return;
		server_->deps.registry.unregister(id_.session_id);
		log_line("[ws] disconnect user=" + id_.user_id + " sid=" + id_.session_id);
		// ustate は利用者 1 つの鍵なので、他に生きているセッションがあれば落とさない。
		if (!server_->deps.registry.is_online(id_.user_id)) {
			try {
				server_->deps.sessions.update_user_state_field(id_.user_id, "session_expired");
			} catch (const std::exception& e) {
				log_line(std::string("[ws] update_user_state failed: ") + e.what());
			}
		}
	}

	// ── 受信 (worker) ──
	void handle_text(const std::string& text) override {
		if (closed_.load()) return;
		const bool guest = id_.is_guest && !promoted_;
		if (guest && text.size() > server_->limits.guest.max_message_bytes) {
			close(1009, "Message too large");
			return;
		}
		const auto msg = core::ws::parse_client_message(text, server_->limits.ws_max_message_bytes);
		if (!msg) {
			send(core::ws::error_message("invalid_message", "Failed to parse message"));
			return;
		}
		using Type = core::ws::ClientMessage::Type;
		if (guest) {
			if (msg->type == Type::relay) {
				send(core::ws::error_message("guest_restricted", "Guest sessions cannot use relay"));
			} else if (msg->type == Type::module_request) {
				if (msg->module != "auth") {
					send(core::ws::error_message("guest_restricted", "Guest sessions can only use 'auth' module. Got '" + msg->module + "'"));
				} else {
					handle_guest_auth(*msg);
				}
			}
			return;
		}
		try {
			if (!session_is_active()) return;
		} catch (const std::exception&) {
			return;
		}
		switch (msg->type) {
		case Type::pong:
			try {
				server_->deps.sessions.update_last_ping(id_.user_id, msg->ts);
			} catch (const std::exception&) {
			}
			return;
		case Type::module_request:
			return handle_module_request(*msg);
		case Type::relay:
			return handle_relay(*msg);
		case Type::unknown:
			return;
		}
	}

	/**
	 * ws/guest.ts handleGuestAuthCommand + handler.ts の昇格。mfa-verify が通れば新しいセッションを作り、
	 * 同じ接続のまま認証済みにする (authenticated)。失敗は auth_error。
	 */
	void handle_guest_auth(const core::ws::ClientMessage& msg) {
		Json result;
		try {
			result = guest_auth_command(msg.action, msg.payload);
		} catch (const std::exception& e) {
			send(core::ws::error_message("auth_error", guest_error_message(e)));
			return;
		}
		const auto str = [&result](const char* k) -> std::string {
			const auto it = result.find(k);
			return it != result.end() && it->is_string() ? it->get<std::string>() : std::string();
		};
		const std::string user_id = str("userId");
		const std::string access_token = str("accessToken");
		const std::string refresh_token = str("refreshToken");
		if (user_id.empty() || access_token.empty() || refresh_token.empty()) {
			send(core::ws::module_response("auth", msg.action, std::move(result)));
			return;
		}
		if (closed_.load()) return;
		const std::string new_session_id = random_uuid();
		const auto now = core::now_ms();
		UserFullState state;
		try {
			server_->deps.sessions.put_session(new_session_id, user_id, now + session_ttl_secs * 1000, access_token);
			state.user_id = user_id;
			state.session_id = new_session_id;
			state.last_ping_at = static_cast<double>(now / 1000);
		} catch (const std::exception& e) {
			send(core::ws::error_message("auth_error", guest_error_message(e)));
			return;
		}
		if (id_.guest_source) {
			server_->guests.release(*id_.guest_source);
			id_.guest_source.reset();
		}
		id_.user_id = user_id;
		id_.session_id = new_session_id;
		promoted_.store(true);
		server_->deps.registry.register_session(new_session_id, user_id, self_as<WsSession>());
		try {
			server_->deps.sessions.set_user_state(state);
		} catch (const std::exception& e) {
			log_line(std::string("[ws] set_user_state failed: ") + e.what());
		}
		Json authenticated = Json::object();
		authenticated["type"] = "authenticated";
		authenticated["session_id"] = new_session_id;
		authenticated["user_state"] = state.to_json();
		authenticated["access_token"] = access_token;
		authenticated["refresh_token"] = refresh_token;
		send(authenticated);
		log_line("[ws] guest promoted user=" + user_id + " sid=" + new_session_id);
		on_strand([self = self_as<WsSession>()] {
			self->guest_timer_.cancel();
			self->arm_ping();
		});
	}

	Json guest_auth_command(const std::string& action, const Json& payload) {
		if (payload.is_null()) throw AppError(400, "Payload required");
		if (action == "register" || action == "login") {
			throw AppError(410, "This sign-in method has been retired. Sign in with a passkey. (password)", "login_method_retired");
		}
		MfaDeps mfa{server_->deps.db, server_->deps.redis, server_->deps.config, server_->deps.mail};
		const auto field = [](const Json& p, const char* k) {
			const auto it = p.find(k);
			return it != p.end() && it->is_string() ? it->get<std::string>() : std::string();
		};
		if (action == "mfa-verify") {
			const Json input = parse_mfa_input(payload);
			return verify_mfa_challenge(mfa, field(input, "mfaToken"), require_mfa_method(input), field(input, "code"), "guest",
			                            std::nullopt, std::nullopt,
			                            [&mfa](const MfaUser& u, io::Database& tx, const Json& a) { return issue_mfa_login(mfa, u, tx, a); });
		}
		if (action == "mfa-send-code") {
			const Json input = parse_mfa_input(payload);
			send_mfa_challenge_code(mfa, field(input, "mfaToken"), require_mfa_method(input), "guest");
			return Json::object();
		}
		throw AppError(400, "Guest auth action '" + action + "' not supported. Use 'register' or 'login'.");
	}

	/** Node 版は err.message をそのまま返す。ここでは業務エラーの文言だけ返し、DB などの内部の文言は伏せる (PORTING.md §4)。 */
	std::string guest_error_message(const std::exception& e) const {
		return classify_error(e, server_->deps.config.is_development).message;
	}

	void handle_module_request(const core::ws::ClientMessage& msg) {
		const auto t0 = core::now_ms();
		Json ids = Json::object();
		if (msg.payload.is_object()) {
			for (const char* k : {"projectKey", "key", "moduleKey", "id", "groupId"}) {
				if (const auto it = msg.payload.find(k); it != msg.payload.end() && it->is_string()) ids[k] = *it;
			}
		}
		const auto action_log = [&](const std::string& status, const std::optional<std::string>& error) {
			Json line = Json::object();
			line["ts"] = core::to_iso8601(core::now_ms());
			line["userId"] = id_.user_id;
			line["sessionId"] = id_.session_id;
			line["module"] = msg.module;
			line["action"] = msg.action;
			for (const auto& [k, v] : ids.items()) line[k] = v;
			line["status"] = status;
			if (error) line["error"] = *error;
			line["durationMs"] = core::now_ms() - t0;
			log_line("[action] " + lapilli::json::stringify(line));
		};
		try {
			Json result = server_->deps.dispatcher.dispatch(id_.user_id, id_.session_id, msg.module, msg.action, msg.payload, msg.action_proof.value_or(""));
			if (msg.module == "user_access" && msg.action == "decide") {
				server_->deps.registry.close_user(lapilli::text::ascii_lower(msg.payload.at("userId").get<std::string>()),
				                                  "Account access changed");
			}
			send(core::ws::module_response(msg.module, msg.action, std::move(result)));
			action_log("ok", std::nullopt);
		} catch (const std::exception& e) {
			send(core::ws::error_message("command_error", e.what()));
			action_log("error", std::string(e.what()));
		}
	}

	void handle_relay(const core::ws::ClientMessage& msg) {
		RelayGroup group;
		try {
			group = relay_group(id_.user_id);
		} catch (const std::exception&) {
			send(core::ws::error_message("relay_forbidden", "Relay is limited to your own sessions"));
			return;
		}
		if (!server_->deps.registry.relay(id_.session_id, id_.user_id, msg.target, msg.payload, group)) {
			send(core::ws::error_message("relay_forbidden", "Relay is limited to your own sessions"));
		}
	}

	/**
	 * 連携しているアカウントのセッションも同じ利用者として届ける (account-federation §3)。
	 * Node 版 (handler.ts) と同じく subject は serviceSubjectId、宛先は accountIdsForSubjectOrUser:
	 *   - 連携に属していれば、その連携の番号と全メンバー
	 *   - 属していなくても、自分の id が連携の番号のまま残っていれば (外れた founder) その連携の全メンバー
	 *   - どちらでもなければ自分だけ
	 */
	RelayGroup relay_group(const std::string& user_id) {
		auto& db = server_->deps.db;
		const auto members_of = [&db](const std::string& federation_id) {
			std::vector<std::string> ids;
			const auto rows = db.query(
			    "SELECT user_id::text AS member FROM account_federation_members WHERE federation_id = $1", {federation_id});
			for (std::size_t i = 0; i < rows.size(); ++i) ids.push_back(rows.at(i, "member").value_or(""));
			return ids;
		};
		const auto membership = db.query(
		    "SELECT f.id::text AS federation_id, f.subject_id::text AS subject_id "
		    "FROM account_federation_members m JOIN account_federations f ON f.id = m.federation_id "
		    "WHERE m.user_id = $1 LIMIT 1",
		    {user_id});
		if (!membership.empty()) {
			return RelayGroup{membership.at(0, "subject_id").value_or(user_id),
			                  members_of(membership.at(0, "federation_id").value_or(""))};
		}
		const auto owned = db.query("SELECT id::text AS federation_id FROM account_federations WHERE subject_id = $1 LIMIT 1",
		                            {user_id});
		if (owned.empty()) return RelayGroup{user_id, {user_id}};
		return RelayGroup{user_id, members_of(owned.at(0, "federation_id").value_or(""))};
	}

	asio::steady_timer ping_timer_;
	asio::steady_timer guest_timer_;
	// worker の待ち行列の中だけで触る (待ち行列の mutex が順序を作る)。
	Identity id_;
	// guest_timer_ (strand) からも読むので atomic。
	std::atomic<bool> promoted_{false};
};

// Ticket credentials are never echoed or logged. Each message rechecks the Redis
// session and the user's current auth epoch and MFA revision on a worker.
class CompositeWsSession final : public WsChannel {
  public:
	CompositeWsSession(std::shared_ptr<WsServer::Impl> server, std::unique_ptr<ConnectionSlot> slot,
	                   beast::tcp_stream &&stream, std::string ticket)
	    : WsChannel(server, std::move(slot), std::move(stream), server->limits.ws_max_message_bytes),
	      timer_(ws_.get_executor()), ticket_(std::move(ticket)) {}

  private:
	std::chrono::seconds idle_timeout() const override { return std::chrono::seconds(60); }
	void cancel_timers() override { timer_.cancel(); }
	void on_close_task() override {}
	void arm() {
		if (closed_.load() || closing_)
			return;
		timer_.expires_after(server_->limits.ping_interval);
		timer_.async_wait([self = self_as<CompositeWsSession>()](beast::error_code ec) {
			if (ec || self->closed_.load() || self->closing_)
				return;
			self->send(Json{{"type", "ping"}, {"ts", core::now_ms() / 1000}});
			self->arm();
		});
	}
	void on_open_task() override {
		run(std::nullopt);
		on_strand([self = self_as<CompositeWsSession>()] { self->arm(); });
	}
	void handle_text(const std::string &text) override { run(text); }
	void run(const std::optional<std::string> &msg) {
		if (closed_.load() || done_)
			return;
		auto &deps = server_->deps;
		AuthDeps d{deps.db, deps.sessions, deps.config, &deps.projects};
		try {
			auto response = composite::process(d, deps.mail, ticket_, msg);
			for (auto &item : response.messages)
				send(item);
			if (response.close) {
				done_ = true;
				close_with(response.close, response.reason);
			}
		} catch (const std::exception &) {
			done_ = true;
			send(Json{{"type", "error"}, {"retryable", false}, {"reason", "Device verification failed"}});
			close_with(4403, "Device verification failed");
		}
	}
	asio::steady_timer timer_;
	std::string ticket_;
	bool done_ = false;
};

// ── /ws/project の 1 接続 (ws/project-handler.ts) ──────────────

class ProjectWsSession final : public WsChannel {
public:
	ProjectWsSession(std::shared_ptr<WsServer::Impl> server, std::unique_ptr<ConnectionSlot> slot, beast::tcp_stream&& stream,
	                 ProjectClaims claims, std::optional<std::string> ip)
	    : WsChannel(server, std::move(slot), std::move(stream), server->limits.project_ws_max_message_bytes),
	      ping_timer_(ws_.get_executor()), expiry_timer_(ws_.get_executor()), claims_(std::move(claims)),
	      connection_id_("proj_" + random_uuid()), ip_(std::move(ip)) {}

private:
	void cancel_timers() override {
		ping_timer_.cancel();
		expiry_timer_.cancel();
	}

	void on_open_task() override {
		std::weak_ptr<ProjectWsSession> weak = self_as<ProjectWsSession>();
		server_->deps.projects.add(claims_.project_key, connection_id_, claims_.client_id, claims_.credential_generation, [weak] {
			if (auto self = weak.lock()) self->close_with(4001, "project credential rotated");
		});
		registered_ = true;
		send(Json{{"type", "connected"}, {"connection_id", connection_id_}, {"project_key", claims_.project_key},
		          {"client_id", claims_.client_id}});
		Json event{{"projectKey", claims_.project_key}, {"clientId", claims_.client_id}, {"connectionId", connection_id_}};
		if (ip_) event["ip"] = *ip_;
		log_auth_event("project.ws.connect", event);
		auto self = self_as<ProjectWsSession>();
		on_strand([self] {
			self->arm_ping();
			// トークンの期限で 4001 (project token expired)。
			const auto remaining_ms = std::max<std::int64_t>(0, self->claims_.exp * 1000 - core::now_ms());
			self->expiry_timer_.expires_after(std::chrono::milliseconds(remaining_ms));
			self->expiry_timer_.async_wait([self](beast::error_code ec) {
				if (!ec && !self->closed_.load()) self->close_with(4001, "project token expired");
			});
		});
	}

	void arm_ping() {
		if (closed_.load()) return;
		ping_timer_.expires_after(server_->limits.project_ping_interval);
		ping_timer_.async_wait([self = self_as<ProjectWsSession>()](beast::error_code ec) {
			if (ec || self->closed_.load()) return;
			self->send(Json{{"type", "ping"}, {"ts", core::now_ms() / 1000}});
			self->arm_ping();
		});
	}

	void handle_text(const std::string& text) override {
		if (closed_.load()) return;
		Json msg;
		try {
			msg = lapilli::json::parse(text);
		} catch (const std::exception&) {
			send(Json{{"type", "error"}, {"code", "invalid_message"}, {"message", "Failed to parse message"}});
			return;
		}
		// 形の合わないメッセージ (pong を含む) は Node 版と同じく黙って捨てる。
		if (!msg.is_object() || msg.value("type", Json()) != "module_request") return;
		const auto str = [&msg](const char* key) -> std::string {
			const auto it = msg.find(key);
			return it != msg.end() && it->is_string() ? it->get<std::string>() : std::string();
		};
		const std::string module = str("module");
		const std::string action = str("action");
		if (module.empty() || action.empty()) return;
		const Json request_id = msg.contains("request_id") ? msg["request_id"] : Json();
		const Json payload = msg.contains("payload") && !msg["payload"].is_null() ? msg["payload"] : Json::object();
		const auto with_request_id = [&request_id](Json reply) {
			// request_id が無ければキーごと出さない (JSON.stringify は undefined を落とす)。
			if (!request_id.is_null()) reply["request_id"] = request_id;
			return reply;
		};
		try {
			// 要求ごとに期限と資格情報の世代を確かめる (入れ替え・無効化の後は 4001 で切る)。
			const bool current = claims_.exp * 1000 > core::now_ms() &&
			                     is_current_project_credential(server_->deps.db, claims_.client_id, claims_.project_key,
			                                                   claims_.credential_generation);
			if (!current) {
				close_with(4001, "project session expired or revoked");
				return;
			}
			ProjectCommandContext ctx{claims_.project_key, server_->deps.db, server_->deps.config, server_->deps.projects, server_->deps.redis, server_->deps.mail};
			Json result = server_->deps.project_dispatcher.dispatch(ctx, module, action, payload);
			Json reply = Json::object();
			reply["type"] = "module_response";
			reply = with_request_id(std::move(reply));
			reply["module"] = module;
			reply["action"] = action;
			reply["payload"] = std::move(result);
			send(reply);
		} catch (const std::exception& e) {
			Json reply = Json::object();
			reply["type"] = "error";
			reply = with_request_id(std::move(reply));
			reply["code"] = "command_error";
			reply["message"] = public_project_command_error(module, e);
			reply["module"] = module;
			reply["action"] = action;
			send(reply);
		}
	}

	void on_close_task() override {
		if (!registered_) return;
		server_->deps.projects.remove(claims_.project_key, connection_id_);
		log_auth_event("project.ws.disconnect", Json{{"projectKey", claims_.project_key}, {"clientId", claims_.client_id},
		                                             {"connectionId", connection_id_}});
	}

	asio::steady_timer ping_timer_;
	asio::steady_timer expiry_timer_;
	ProjectClaims claims_;
	std::string connection_id_;
	std::optional<std::string> ip_;
	bool registered_ = false; // worker の待ち行列の中だけで触る
};

// ── HTTP の 1 接続 ────────────────────────────────────────────

class HttpSession : public std::enable_shared_from_this<HttpSession> {
public:
	HttpSession(std::shared_ptr<WsServer::Impl> server, std::unique_ptr<ConnectionSlot> slot, tcp::socket&& socket)
	    : server_(std::move(server)), slot_(std::move(slot)), stream_(std::move(socket)) {}
	HttpSession(const HttpSession&) = delete;
	HttpSession& operator=(const HttpSession&) = delete;
	~HttpSession() {
		if (live_id_ != 0) server_->untrack(live_id_);
	}

	void start() {
		live_id_ = server_->track([weak = weak_from_this()] {
			if (auto self = weak.lock()) {
				asio::post(self->stream_.get_executor(), [self] {
					beast::error_code ignored;
					self->stream_.socket().close(ignored);
				});
			}
		});
		asio::dispatch(stream_.get_executor(), beast::bind_front_handler(&HttpSession::do_read, shared_from_this()));
	}

private:
	void do_read() {
		parser_.emplace();
		parser_->header_limit(static_cast<std::uint32_t>(server_->limits.http_header_bytes));
		parser_->body_limit(server_->limits.http_body_bytes);
		stream_.expires_after(std::chrono::seconds(30));
		http::async_read(stream_, buffer_, *parser_, beast::bind_front_handler(&HttpSession::on_read, shared_from_this()));
	}

	void on_read(beast::error_code ec, std::size_t) {
		if (ec == http::error::end_of_stream) return shutdown();
		if (ec == http::error::header_limit) return write(text_response(http::status::request_header_fields_too_large, "Header too large", 11));
		if (ec == http::error::body_limit) return write(text_response(http::status::payload_too_large, "Payload too large", 11));
		if (ec) return;
		Request req = parser_->release();
		if (websocket::is_upgrade(req)) return handle_upgrade(std::move(req));
		const std::string target(req.target());
		const auto path = target.substr(0, target.find('?'));
		if (req.method() == http::verb::get && path == "/api/consent/ticket")
			return handle_auth(std::move(req), "consent/ticket");
		if (req.method() == http::verb::post && path == "/api/consent/decide")
			return handle_auth(std::move(req), "consent/decide");
		if (req.method() == http::verb::post &&
		    (path == "/api/auth/composite-onsite/available" || path == "/api/auth/composite-onsite/begin" ||
		     path == "/api/auth/composite-onsite/finish"))
			return handle_auth(std::move(req), path.substr(10));
		if (req.method() == http::verb::post && path == "/api/mfa/onsite/attestations")
			return handle_auth(std::move(req), "venue/mfa");
		if (req.method() == http::verb::get && path == "/api/auth/venue-registration/status")
			return handle_auth(std::move(req), "venue/status");
		if (req.method() == http::verb::post && path == "/api/auth/venue-registration/start")
			return handle_auth(std::move(req), "venue/start");
		if (req.method() == http::verb::post && path == "/api/auth/venue-registration/attestations")
			return handle_auth(std::move(req), "venue/attestations");
		if (req.method() == http::verb::get && path == "/api/admin/projects/schema-export")
			return handle_auth(std::move(req), "admin/schema-export");
		constexpr std::string_view kiosks = "/api/admin/onsite-kiosks";
		if (path == kiosks && (req.method() == http::verb::get || req.method() == http::verb::post)) {
			bool list = req.method() == http::verb::get;
			return handle_auth(std::move(req), list ? "kiosk/list" : "kiosk/register");
		}
		if (req.method() == http::verb::post && path.starts_with("/api/admin/onsite-kiosks/") &&
		    path.ends_with("/revoke") && path.size() > kiosks.size() + 8 &&
		    path.find('/', kiosks.size() + 1) == path.size() - 7)
			return handle_auth(std::move(req), "kiosk/revoke/" + std::string(path.substr(kiosks.size()+1, path.size()-kiosks.size()-8)));
		if (path.starts_with("/api/federation/") && path.size() > 16 && path.find('/',16) == std::string::npos && req.method() == http::verb::post)
			return handle_auth(std::move(req), path.substr(5));
		if (path.starts_with("/api/identity/")) {
			const auto name = path.substr(14);
			if ((req.method() == http::verb::get && (name == "roster" || name == "face-consent/policy" ||
			     name == "face-consent/status" || name == "face-consents" || name == "face-revocations")) ||
			    (req.method() == http::verb::post && (name == "face-consent" || name == "face-consent/revoke")))
				return handle_auth(std::move(req), path.substr(5));
			if (req.method() == http::verb::delete_ && name == "face-consent")
				return handle_auth(std::move(req), "identity/withdraw");
		}
		if (auto action = auth_action(req)) return handle_auth(std::move(req), std::move(*action));
		if (auto action = mfa_action(req)) return handle_mfa(std::move(req), std::move(*action));
		if (req.method() == http::verb::get && std::string(req.target()).substr(0, std::string(req.target()).find('?')) == "/api/auth/me") {
			return handle_auth(std::move(req), std::string());
		}
		return write(handle_http(req));
	}

	Response handle_http(const Request& req) {
		const Config& config = server_->deps.config;
		const std::string target(req.target());
		const std::string path = target.substr(0, target.find('?'));
		if (req.method() == http::verb::options) {
			Response res{http::status::no_content, req.version()};
			res.set(http::field::access_control_allow_origin, config.frontend_url);
			res.set(http::field::access_control_allow_methods, "GET, POST, PUT, DELETE, OPTIONS");
			res.set(http::field::access_control_allow_headers,
			        "Content-Type, Authorization, X-Cernere-Action-Proof, X-Cernere-Rotation-Id, X-Cernere-Step-Up");
			res.set(http::field::access_control_allow_credentials, "true");
			res.keep_alive(req.keep_alive());
			res.prepare_payload();
			return res;
		}
		if (req.method() == http::verb::get && path == "/.well-known/cernere-public-key") {
			Response res = json_response(config, http::status::ok, public_keys_body(config), req.version(), req.keep_alive());
			res.set(http::field::cache_control, "public, max-age=600");
			return res;
		}
		if (req.method() == http::verb::get && path == "/health") {
			Json body = Json::object();
			body["status"] = "ok";
			body["service"] = "cernere";
			body["version"] = config.version;
			body["timestamp"] = core::to_iso8601(core::now_ms());
			return json_response(config, http::status::ok, body, req.version(), req.keep_alive());
		}
		return json_response(config, http::status::not_found, Json{{"error", "Not found"}}, req.version(), req.keep_alive());
	}

	// POST /api/auth/:action (1 階層) と /api/auth/exchange/self・/api/auth/code/exchange。それ以外の /api/auth/... は別の受け口 (未移植は 404)。
	static std::optional<std::string> auth_action(const Request& req) {
		if (req.method() != http::verb::post) return std::nullopt;
		const std::string target(req.target());
		const std::string path = target.substr(0, target.find('?'));
		constexpr std::string_view prefix = "/api/auth/";
		if (path.rfind(prefix, 0) != 0) return std::nullopt;
		std::string action = path.substr(prefix.size());
		if (action.empty()) return std::nullopt;
		if ((action.starts_with("service/") || action.starts_with("device/") || action.starts_with("composite/") || action.starts_with("action/") || action.starts_with("passkey/")) && action.back() != '/' &&
		    action.find('/', action.find('/') + 1) == std::string::npos) return action;
		if (action.find('/') != std::string::npos && action != "exchange/self" && action != "code/exchange") return std::nullopt;
		return action;
	}

	// /api/auth/mfa/* (http/mfa-routes.ts): GET status と POST の決まった action だけ。
	static std::optional<std::string> mfa_action(const Request& req) {
		const std::string target(req.target());
		const std::string path = target.substr(0, target.find('?'));
		constexpr std::string_view prefix = "/api/auth/mfa/";
		if (path.rfind(prefix, 0) != 0) return std::nullopt;
		std::string action = path.substr(prefix.size());
		if (req.method() == http::verb::get) return action == "status" ? std::optional<std::string>(action) : std::nullopt;
		if (req.method() != http::verb::post) return std::nullopt;
		static const std::array<std::string_view, 12> posts = {"send-code", "verify", "onsite/start", "manage/begin", "manage/verify",
		                                                        "manage/send-code", "totp/setup", "totp/enable", "totp/disable",
		                                                        "email/setup", "email/enable", "email/disable"};
		if (std::find(posts.begin(), posts.end(), action) == posts.end()) return std::nullopt;
		return action;
	}

	void handle_mfa(Request req, std::string action) {
		const Config& config = server_->deps.config;
		const std::string cf(req["cf-connecting-ip"]);
		auto ip = core::resolve_client_ip(peer_address(stream_.socket()),
		                                  cf.empty() ? std::nullopt : std::optional<std::string_view>(cf), config.trusted_proxies);
		auto self = shared_from_this();
		auto request = std::make_shared<Request>(std::move(req));
		asio::post(server_->pool(), [self, request, action = std::move(action), ip = std::move(ip)] {
			auto& deps = self->server_->deps;
			MfaDeps mfa{deps.db, deps.redis, deps.config, deps.mail};
			const bool post = request->method() == http::verb::post;
			auto reply = std::make_shared<MfaHttpReply>(run_mfa_route(mfa, action, post, request->body(),
			                                                          std::string(request->base()[http::field::authorization]),
			                                                          std::string(request->base()["x-cernere-action-proof"]), ip));
			asio::post(self->stream_.get_executor(), [self, request, reply] {
				Response res = json_response(self->server_->deps.config, static_cast<http::status>(reply->status), reply->body,
				                             request->version(), request->keep_alive());
				res.set(http::field::cache_control, "no-store");
				self->write(std::move(res));
			});
		});
	}

	// action が空なら GET /api/auth/me。
	void handle_auth(Request req, std::string action) {
		const Config& config = server_->deps.config;
		AuthRequestCtx ctx;
		const std::string cf(req["cf-connecting-ip"]);
		ctx.ip = core::resolve_client_ip(peer_address(stream_.socket()),
		                                 cf.empty() ? std::nullopt : std::optional<std::string_view>(cf), config.trusted_proxies);
		if (req.count("cf-connecting-ip") <= 1)
			ctx.device_ip = core::resolve_client_ip(peer_address(stream_.socket()),
			    cf.empty() ? std::nullopt : std::optional<std::string_view>(cf), config.trusted_proxies, true);
		ctx.user_agent = std::string(req[http::field::user_agent]);
		ctx.action_proof = std::string(req["x-cernere-action-proof"]);
		ctx.origin = std::string(req[http::field::origin]);
		if (const auto host = lapilli::url::parse("https://" + std::string(req[http::field::host]))) ctx.hostname = host->hostname;
		ctx.cookie_header = std::string(req[http::field::cookie]);
		ctx.rotation_id = std::string(req["x-cernere-rotation-id"]);
		if (action.starts_with("identity/") || action == "venue/status" || action == "admin/schema-export") {
			const std::string target(req.target());
			if (auto pos = target.find('?'); pos != target.npos) ctx.query = target.substr(pos + 1);
		}
		if (action == "consent/ticket") {
			const std::string target(req.target());
			if (const auto pos = target.find('?'); pos != std::string::npos)
				req.body() = lapilli::url::query_get(lapilli::url::parse_query(target.substr(pos + 1)), "ticket").value_or("");
			else req.body().clear();
		}
		auto self = shared_from_this();
		auto request = std::make_shared<Request>(std::move(req));
		asio::post(server_->pool(), [self, request, action = std::move(action), ctx = std::move(ctx)] {
			AuthDeps deps{self->server_->deps.db, self->server_->deps.sessions, self->server_->deps.config, &self->server_->deps.projects, &self->server_->deps.registry, self->server_->deps.mail};
			const std::string auth_header(request->base()[http::field::authorization]);
			auto reply = std::make_shared<HttpReply>(action.empty() ? run_me_get(deps, auth_header)
			                                                        : run_auth_route(deps, action, request->body(), auth_header, ctx));
			asio::post(self->stream_.get_executor(), [self, request, reply] {
				Response res = json_response(self->server_->deps.config, static_cast<http::status>(reply->status), reply->body,
				                             request->version(), request->keep_alive());
				// 資格情報を返す応答なので共有キャッシュに残させない (Node 版はこの経路に付けていなかった)。
				res.set(http::field::cache_control, "no-store");
				for (const auto& [name, value] : reply->headers) res.set(name, value);
				for (const auto& cookie : reply->cookies) res.insert(http::field::set_cookie, cookie);
				self->write(std::move(res));
			});
		});
	}

	void write(Response res) {
		auto sp = std::make_shared<Response>(std::move(res));
		http::async_write(stream_, *sp, [self = shared_from_this(), sp](beast::error_code ec, std::size_t) {
			if (ec) return;
			if (!sp->keep_alive()) return self->shutdown();
			self->do_read();
		});
	}

	void shutdown() {
		beast::error_code ec;
		stream_.socket().shutdown(tcp::socket::shutdown_send, ec);
	}

	void handle_upgrade(Request req) {
		const Config& config = server_->deps.config;
		const std::string target(req.target());
		const auto qpos = target.find('?');
		const std::string path = target.substr(0, qpos);
		if (path == "/auth/composite-ws") return handle_composite_upgrade(std::move(req));
		if (path == "/ws/project") return handle_project_upgrade(std::move(req));
		if (path != "/auth") {
			// 未知のパスへの upgrade は 404 で断る (PORTING.md §4)。
			return write(json_response(config, http::status::not_found, Json{{"error", "Not found"}}, req.version(), false));
		}
		const auto query = qpos == std::string::npos ? lapilli::url::QueryList{} : lapilli::url::parse_query(target.substr(qpos + 1));
		const auto proto = core::ws::parse_auth_protocol(std::string(req[http::field::sec_websocket_protocol]));
		std::optional<std::string> token;
		std::optional<std::string> session_id;
		if (const auto it = proto.creds.find("bearer"); it != proto.creds.end()) token = it->second;
		else token = lapilli::url::query_get(query, "token");
		if (const auto it = proto.creds.find("session"); it != proto.creds.end()) session_id = it->second;
		else session_id = lapilli::url::query_get(query, "session_id");
		if (token && token->size() > core::jwt::max_token_bytes) token.reset();
		const std::string cf(req["cf-connecting-ip"]);
		const auto ip = core::resolve_client_ip(peer_address(stream_.socket()),
		                                        cf.empty() ? std::nullopt : std::optional<std::string_view>(cf),
		                                        config.trusted_proxies);
		auto self = shared_from_this();
		auto request = std::make_shared<Request>(std::move(req));
		asio::post(server_->pool(), [self, request, token, session_id, ip, echo = proto.echo] {
			std::optional<SessionStore::WsAuth> auth;
			bool failed = false;
			try {
				auth = self->server_->deps.sessions.resolve_ws_auth(token, session_id);
			} catch (const std::exception& e) {
				log_line(std::string("[ws] upgrade auth failed: ") + e.what());
				failed = true;
			}
			asio::post(self->stream_.get_executor(), [self, request, auth, failed, ip, echo] {
				self->finish_upgrade(std::move(*request), auth, failed, ip, echo);
			});
		});
	}

	void handle_composite_upgrade(Request req) {
		const std::string target(req.target());
		auto pos = target.find('?');
		auto protocol = core::ws::parse_auth_protocol(std::string(req[http::field::sec_websocket_protocol]));
		std::string ticket;
		if (auto it = protocol.creds.find("ticket"); it != protocol.creds.end())
			ticket = it->second;
		else if (pos != std::string::npos)
			ticket = lapilli::url::query_get(lapilli::url::parse_query(target.substr(pos + 1)), "ticket").value_or("");
		auto self = shared_from_this();
		auto request = std::make_shared<Request>(std::move(req));
		asio::post(server_->pool(), [self, request, ticket, echo = protocol.echo] {
			auto &deps = self->server_->deps;
			AuthDeps d{deps.db, deps.sessions, deps.config, &deps.projects};
			bool ok = false, failed = false;
			try {
				ok = composite::valid_ticket(d, ticket);
			} catch (const std::exception &) {
				failed = true;
			}
			asio::post(self->stream_.get_executor(), [self, request, ticket, echo, ok, failed] {
				if (failed)
					return self->write(
					    text_response(http::status::service_unavailable, "Service unavailable", request->version()));
				if (!ok)
					return self->write(
					    text_response(http::status::unauthorized, "Invalid or expired ticket", request->version()));
				auto ws = std::make_shared<CompositeWsSession>(self->server_, std::move(self->slot_),
				                                               std::move(self->stream_), ticket);
				ws->accept(std::move(*request), echo);
			});
		});
	}

	// /ws/project: project トークン (bearer subprotocol か ?token=) を worker で検証する。
	void handle_project_upgrade(Request req) {
		const Config& config = server_->deps.config;
		const std::string target(req.target());
		const auto qpos = target.find('?');
		const auto query = qpos == std::string::npos ? lapilli::url::QueryList{} : lapilli::url::parse_query(target.substr(qpos + 1));
		const auto proto = core::ws::parse_auth_protocol(std::string(req[http::field::sec_websocket_protocol]));
		std::optional<std::string> token;
		if (const auto it = proto.creds.find("bearer"); it != proto.creds.end()) token = it->second;
		else token = lapilli::url::query_get(query, "token");
		const std::string cf(req["cf-connecting-ip"]);
		const auto ip = core::resolve_client_ip(peer_address(stream_.socket()),
		                                        cf.empty() ? std::nullopt : std::optional<std::string_view>(cf),
		                                        config.trusted_proxies);
		auto self = shared_from_this();
		auto request = std::make_shared<Request>(std::move(req));
		asio::post(server_->pool(), [self, request, token, ip, echo = proto.echo] {
			std::optional<ProjectClaims> claims;
			bool failed = false;
			try {
				claims = resolve_project_auth(self->server_->deps.db, self->server_->deps.config, token, core::now_ms() / 1000);
			} catch (const std::exception& e) {
				log_line(std::string("[project-ws] upgrade auth failed: ") + e.what());
				failed = true;
			}
			if (!claims && !failed) {
				Json event{{"error", token ? "invalid or expired project token" : "missing project token"}};
				if (ip) event["ip"] = *ip;
				log_auth_event("project.ws.rejected", event);
			}
			asio::post(self->stream_.get_executor(), [self, request, claims, failed, ip, echo] {
				if (failed) {
					// DB の障害は 503 (Node 版は 401 にしていた。PORTING.md §4)。
					return self->write(text_response(http::status::service_unavailable, "Service unavailable", request->version()));
				}
				if (!claims) return self->write(text_response(http::status::unauthorized, "Invalid project token", request->version()));
				auto ws = std::make_shared<ProjectWsSession>(self->server_, std::move(self->slot_), std::move(self->stream_), *claims, ip);
				ws->accept(std::move(*request), echo);
			});
		});
	}

	void finish_upgrade(Request req, const std::optional<SessionStore::WsAuth>& auth, bool failed,
	                    const std::optional<std::string>& ip, const std::optional<std::string>& echo) {
		if (failed) {
			// DB / Redis の障害は 503 (資格情報を捨てさせない)。
			return write(text_response(http::status::service_unavailable, "Service unavailable", req.version()));
		}
		WsSession::Identity identity;
		identity.ip = ip;
		if (auth) {
			identity.user_id = auth->user_id;
			identity.session_id = auth->session_id;
		} else {
			const std::string source = ip.value_or("anon");
			if (!server_->guests.acquire(source)) {
				return write(text_response(http::status::too_many_requests, "Too many guest connections", req.version()));
			}
			identity.is_guest = true;
			identity.guest_source = source;
			identity.session_id = "guest_" + random_uuid();
		}
		auto ws = std::make_shared<WsSession>(server_, std::move(slot_), std::move(stream_), std::move(identity));
		ws->accept(std::move(req), echo);
	}

	std::shared_ptr<WsServer::Impl> server_;
	std::unique_ptr<ConnectionSlot> slot_;
	beast::tcp_stream stream_;
	beast::flat_buffer buffer_;
	std::optional<http::request_parser<http::string_body>> parser_;
	std::uint64_t live_id_ = 0;
};

} // namespace

void WsServer::Impl::do_accept(const std::shared_ptr<tcp::acceptor>& acceptor) {
	acceptor->async_accept(asio::make_strand(ioc), [self = shared_from_this(), acceptor](beast::error_code ec, tcp::socket socket) {
		if (ec) {
			if (!self->stopping.load() && acceptor->is_open()) self->do_accept(acceptor);
			return;
		}
		if (self->connections.fetch_add(1) >= self->limits.max_connections) {
			self->connections.fetch_sub(1);
			beast::error_code ignored;
			socket.close(ignored);
		} else {
			auto slot = std::make_unique<ConnectionSlot>(self);
			std::make_shared<HttpSession>(self, std::move(slot), std::move(socket))->start();
		}
		self->do_accept(acceptor);
	});
}

WsServer::WsServer(ServerDeps deps, ServerLimits limits) : impl_(std::make_shared<Impl>(deps, limits)) {}

WsServer::~WsServer() { stop(); }

unsigned short WsServer::listen(const std::string& host, unsigned short port) {
	const auto address = asio::ip::make_address(host == "localhost" ? "127.0.0.1" : host);
	auto acceptor = std::make_shared<tcp::acceptor>(impl_->ioc);
	const tcp::endpoint endpoint(address, port);
	acceptor->open(endpoint.protocol());
	acceptor->set_option(asio::socket_base::reuse_address(true));
	if (address.is_v6()) acceptor->set_option(asio::ip::v6_only(true));
	acceptor->bind(endpoint);
	acceptor->listen(asio::socket_base::max_listen_connections);
	impl_->acceptors.push_back(acceptor);
	impl_->do_accept(acceptor);
	return acceptor->local_endpoint().port();
}

void WsServer::start() {
	impl_->guard.emplace(impl_->ioc.get_executor());
	impl_->workers_guard.emplace(impl_->workers.get_executor());
	for (unsigned i = 0; i < impl_->limits.worker_threads; ++i) {
		impl_->worker_threads.emplace_back([impl = impl_] {
			impl->workers.run();
			OPENSSL_thread_stop();
		});
	}
	for (unsigned i = 0; i < impl_->limits.io_threads; ++i) {
		impl_->threads.emplace_back([impl = impl_] {
			impl->ioc.run();
			OPENSSL_thread_stop();
		});
	}
}

void WsServer::stop() {
	if (!impl_ || impl_->stopping.exchange(true)) return;
	for (auto& a : impl_->acceptors) {
		beast::error_code ec;
		a->close(ec);
	}
	// 生きている接続を切り、後始末 (ustate の更新を含む) が済んで全部が解放されるまで待つ (最大 5 秒)。
	if (!impl_->threads.empty()) {
		impl_->abort_all();
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (impl_->connections.load() > 0 && std::chrono::steady_clock::now() < deadline) {
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
	}
	impl_->guard.reset();
	impl_->ioc.stop();
	for (auto& t : impl_->threads) {
		if (t.joinable()) t.join();
	}
	impl_->workers_guard.reset();
	impl_->workers.stop();
	for (auto& t : impl_->worker_threads) {
		if (t.joinable()) t.join();
	}
	// stop() の時点でまだ待ち行列に残っていた handler (閉じた acceptor の accept 完了など) は Impl を握っている。
	// 走らせ切らないと Impl → io_context → handler → Impl の循環で残るので、ここで (この thread で) 流し切る。
	// 接続は閉じてあるので、どの handler も誤りで終わるか後始末だけをする。
	for (int round = 0; round < 100; ++round) {
		impl_->ioc.restart();
		impl_->workers.restart();
		const std::size_t ran = impl_->ioc.poll() + impl_->workers.poll();
		if (ran == 0) break;
	}
}

void WsServer::run_until_signal() {
	asio::io_context signals_ctx;
	asio::signal_set signals(signals_ctx, SIGINT, SIGTERM);
	signals.async_wait([](beast::error_code, int) {});
	signals_ctx.run();
	stop();
}

} // namespace cr::app

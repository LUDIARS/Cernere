// Domain: websocket-transport
// @spec WebSocket プロトコル / 経路 1: `/auth` (ユーザ WS)
#include "app/ws_user_session.hpp"

#include <cstdint>
#include <utility>
#include <vector>

#include <boost/system/error_code.hpp>

#include "app/auth_http.hpp"
#include "app/session_store.hpp"
#include "core/log.hpp"
#include "core/time.hpp"
#include "lapilli/text.hpp"

namespace cr::app::front {

using boost::system::error_code;

WsSession::WsSession(std::shared_ptr<WsServer::Impl> server, Identity identity)
    : WsChannel(server, server->limits.ws_max_message_bytes), ping_timer_(timer_executor()), guest_timer_(timer_executor()),
      id_(std::move(identity)) {}

void WsSession::deliver(Json message) {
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

void WsSession::close(int code, const std::string& reason) { close_with(code, reason); }

void WsSession::on_not_opened() {
	// 開かなかったゲストの枠は返す。
	if (id_.guest_source) server_->guests.release(*id_.guest_source);
}

void WsSession::cancel_timers() {
	ping_timer_.cancel();
	guest_timer_.cancel();
}

void WsSession::on_open_task() {
	if (id_.is_guest) {
		send(core::ws::guest_connected_message(id_.session_id));
		auto self = self_as<WsSession>();
		on_strand([self] {
			if (self->closed_.load()) return; // 開いてすぐ切れた。取り消しは済んでいるので、もう時計を始めない
			self->guest_timer_.expires_after(self->server_->limits.guest.lifetime);
			self->guest_timer_.async_wait([self](error_code ec) {
				if (ec) return;
				if (!self->closed_.load() && self->id_.is_guest) self->close(1008, "Guest session expired");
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
		core::log::error(std::string("[ws] set_user_state failed: ") + e.what());
	}
	send(core::ws::connected_message(id_.session_id, state.to_json()));
	core::log::info("[ws] connect user=" + id_.user_id + " session=" + session_log_label(id_.session_id));
	auto self = self_as<WsSession>();
	on_strand([self] { self->arm_ping(); });
}

void WsSession::arm_ping() {
	if (closed_.load()) return;
	ping_timer_.expires_after(server_->limits.ping_interval);
	ping_timer_.async_wait([self = self_as<WsSession>()](error_code ec) {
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

bool WsSession::session_is_active() {
	const auto session = server_->deps.sessions.get_session(id_.session_id);
	if (closed_.load()) return false;
	if (session && session->user_id == id_.user_id) return true;
	server_->deps.sessions.delete_session(id_.session_id);
	if (!closed_.load()) close(1008, "Session revoked");
	return false;
}

void WsSession::on_close_task() {
	chains_.reset();
	if (id_.guest_source) {
		server_->guests.release(*id_.guest_source);
		id_.guest_source.reset();
	}
	if (id_.is_guest) return;
	server_->deps.registry.unregister(id_.session_id);
	core::log::info("[ws] disconnect user=" + id_.user_id + " session=" + session_log_label(id_.session_id));
	// ustate は利用者 1 つの鍵なので、他に生きているセッションがあれば落とさない。
	try {
		server_->deps.sessions.expire_user_state(id_.user_id, [this] { return server_->deps.registry.is_online(id_.user_id); });
	} catch (const std::exception& e) {
		core::log::error(std::string("[ws] update_user_state failed: ") + e.what());
	}
}

void WsSession::handle_text(const std::string& text) {
	if (closed_.load()) return;
	const bool guest = id_.is_guest;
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
		return handle_chain(text);
	}
}

void WsSession::handle_chain(const std::string& text) {
	if (server_->deps.chains == nullptr) return;
	if (!chains_) {
		chains_ = std::make_unique<chain::ScreenLink>(*server_->deps.chains, id_.user_id, [weak = weak_from_this()](std::string message) {
			if (const auto self = weak.lock()) std::static_pointer_cast<WsSession>(self)->deliver_chain(std::move(message));
		});
	}
	if (!chains_->handle(text)) close(1008, "Unknown chain message");
}

void WsSession::deliver_chain(std::string message) {
	enqueue([self = self_as<WsSession>(), message = std::move(message)]() mutable {
		try {
			if (!self->closed_.load() && self->session_is_active()) self->send_text(std::move(message));
		} catch (const std::exception&) {
			self->close(1011, "Session could not be verified");
		}
	}, false);
}

void WsSession::handle_guest_auth(const core::ws::ClientMessage& msg) {
	// ログインはパスキー (HTTP) だけなので、ゲストの接続から認証済みになる操作は無い。
	const auto refuse = [this](const std::string& message) { send(core::ws::error_message("auth_error", message)); };
	if (msg.payload.is_null()) return refuse("Payload required");
	const bool password = msg.action == "register" || msg.action == "login";
	if (password || msg.action == "mfa-verify") {
		return refuse(std::string("This sign-in method has been retired. Sign in with a passkey. (") + (password ? "password" : "mfa") + ")");
	}
	refuse("Guest auth action '" + msg.action + "' not supported. Use 'register' or 'login'.");
}

void WsSession::handle_module_request(const core::ws::ClientMessage& msg) {
	const auto t0 = core::now_ms();
	Json ids = Json::object();
	if (msg.module != "delegation" && msg.payload.is_object()) {
		for (const char* k : {"projectKey", "key", "moduleKey", "id", "groupId"}) {
			if (const auto it = msg.payload.find(k); it != msg.payload.end() && it->is_string()) ids[k] = *it;
		}
	}
	const auto action_log = [&](const std::string& status, const std::optional<std::string>& error) {
		Json line = Json::object();
		line["ts"] = core::to_iso8601(core::now_ms());
		line["userId"] = id_.user_id;
		line["session"] = session_log_label(id_.session_id);
		line["module"] = msg.module;
		line["action"] = msg.action;
		for (const auto& [k, v] : ids.items()) line[k] = v;
		line["status"] = status;
		if (error) line["error"] = *error;
		line["durationMs"] = core::now_ms() - t0;
		core::log::info("[action] " + lapilli::json::stringify(line));
	};
	try {
		Json result = server_->deps.dispatcher.dispatch(id_.user_id, id_.session_id, msg.module, msg.action, msg.payload,
		                                                msg.action_proof.value_or(""));
		if (msg.module == "user_access" && msg.action == "decide") {
			// 許可状態を変えた相手の接続は、この応答の前に切る (決定の後の操作を古い権限で通さない)。
			server_->deps.registry.close_user(lapilli::text::ascii_lower(msg.payload.at("userId").get<std::string>()),
			                                  "Account access changed");
		}
		send(core::ws::module_response(msg.module, msg.action, std::move(result)));
		action_log("ok", std::nullopt);
	} catch (const std::exception& e) {
		// DB / Redis の例外は文言を出さない。業務エラーの文言はそのまま返す。
		send(core::ws::error_message("command_error", is_storage_failure(e) ? "Command failed" : e.what()));
		action_log("error", std::string(e.what()));
	}
}

void WsSession::handle_relay(const core::ws::ClientMessage& msg) {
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

RelayGroup WsSession::relay_group(const std::string& user_id) {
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
} // namespace cr::app::front

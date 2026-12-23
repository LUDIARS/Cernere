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
			self->guest_timer_.expires_after(self->server_->limits.guest.lifetime);
			self->guest_timer_.async_wait([self](error_code ec) {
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
		core::log::error(std::string("[ws] set_user_state failed: ") + e.what());
	}
	send(core::ws::connected_message(id_.session_id, state.to_json()));
	core::log::info("[ws] connect user=" + id_.user_id + " sid=" + id_.session_id);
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
	if (id_.guest_source) {
		server_->guests.release(*id_.guest_source);
		id_.guest_source.reset();
	}
	if (id_.is_guest && !promoted_) return;
	server_->deps.registry.unregister(id_.session_id);
	core::log::info("[ws] disconnect user=" + id_.user_id + " sid=" + id_.session_id);
	// ustate は利用者 1 つの鍵なので、他に生きているセッションがあれば落とさない。
	if (!server_->deps.registry.is_online(id_.user_id)) {
		try {
			server_->deps.sessions.update_user_state_field(id_.user_id, "session_expired");
		} catch (const std::exception& e) {
			core::log::error(std::string("[ws] update_user_state failed: ") + e.what());
		}
	}
}

void WsSession::handle_text(const std::string& text) {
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

void WsSession::handle_guest_auth(const core::ws::ClientMessage& msg) {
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
		core::log::error(std::string("[ws] set_user_state failed: ") + e.what());
	}
	Json authenticated = Json::object();
	authenticated["type"] = "authenticated";
	authenticated["session_id"] = new_session_id;
	authenticated["user_state"] = state.to_json();
	authenticated["access_token"] = access_token;
	authenticated["refresh_token"] = refresh_token;
	send(authenticated);
	core::log::info("[ws] guest promoted user=" + user_id + " sid=" + new_session_id);
	on_strand([self = self_as<WsSession>()] {
		self->guest_timer_.cancel();
		self->arm_ping();
	});
}

Json WsSession::guest_auth_command(const std::string& action, const Json& payload) {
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

std::string WsSession::guest_error_message(const std::exception& e) const {
	return classify_error(e, server_->deps.config.is_development).message;
}

void WsSession::handle_module_request(const core::ws::ClientMessage& msg) {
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
		send(core::ws::error_message("command_error", e.what()));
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

// Domain: project-definition
// @spec WebSocket プロトコル / 経路 2: `/ws/project` (プロジェクト WS)
#include "app/ws_project_session.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <utility>

#include <boost/system/error_code.hpp>

#include "app/auth_http.hpp"
#include "app/session_store.hpp"
#include "core/time.hpp"

namespace cr::app::front {

using boost::system::error_code;

ProjectWsSession::ProjectWsSession(std::shared_ptr<WsServer::Impl> server, ProjectClaims claims, std::optional<std::string> ip)
    : WsChannel(server, server->limits.project_ws_max_message_bytes), ping_timer_(timer_executor()),
      expiry_timer_(timer_executor()), claims_(std::move(claims)), connection_id_("proj_" + random_uuid()), ip_(std::move(ip)) {}

void ProjectWsSession::cancel_timers() {
	ping_timer_.cancel();
	expiry_timer_.cancel();
}

void ProjectWsSession::on_open_task() {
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
		if (self->closed_.load()) return; // 開いてすぐ切れた。取り消しは済んでいるので、もう時計を始めない
		self->arm_ping();
		// トークンの期限で 4001 (project token expired)。
		const auto remaining_ms = std::max<std::int64_t>(0, self->claims_.exp * 1000 - core::now_ms());
		self->expiry_timer_.expires_after(std::chrono::milliseconds(remaining_ms));
		self->expiry_timer_.async_wait([self](error_code ec) {
			if (!ec && !self->closed_.load()) self->close_with(4001, "project token expired");
		});
	});
}

void ProjectWsSession::arm_ping() {
	if (closed_.load()) return;
	ping_timer_.expires_after(server_->limits.project_ping_interval);
	ping_timer_.async_wait([self = self_as<ProjectWsSession>()](error_code ec) {
		if (ec || self->closed_.load()) return;
		self->send(Json{{"type", "ping"}, {"ts", core::now_ms() / 1000}});
		self->arm_ping();
	});
}

void ProjectWsSession::handle_text(const std::string& text) {
	if (closed_.load()) return;
	Json msg;
	try {
		msg = lapilli::json::parse(text);
#ifdef CR_DELEGATION_LAB
		if (msg.is_object() && msg.contains("module") && msg.at("module") == "operator" &&
		    msg.contains("action") && msg.at("action").is_string() &&
		    msg.at("action").get_ref<const std::string&>().starts_with("grant")) {
			msg = lapilli::json::parse_strict(text, {{16384, 128, 8}});
		}
#endif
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
	const auto add_request_id = [&request_id](Json& reply) {
		// request_id が無ければキーごと出さない (JSON.stringify は undefined を落とす)。
		if (!request_id.is_null()) reply["request_id"] = request_id;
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
		ProjectCommandContext ctx{claims_.project_key, server_->deps.db, server_->deps.config, server_->deps.projects,
		                          server_->deps.redis, server_->deps.external, &claims_};
		Json result = server_->deps.project_dispatcher.dispatch(ctx, module, action, payload);
		Json reply = Json::object();
		reply["type"] = "module_response";
		add_request_id(reply);
		reply["module"] = module;
		reply["action"] = action;
		reply["payload"] = std::move(result);
		send(reply);
	} catch (const std::exception& e) {
		Json reply = Json::object();
		reply["type"] = "error";
		add_request_id(reply);
		reply["code"] = "command_error";
		reply["message"] = public_project_command_error(module, e);
		const auto failure = classify_project_failure(e);
		reply["error"] = Json{{"code", failure.code}, {"retryable", failure.retryable}};
		reply["module"] = module;
		reply["action"] = action;
		send(reply);
	}
}

void ProjectWsSession::on_close_task() {
	if (!registered_) return;
	server_->deps.projects.remove(claims_.project_key, connection_id_);
	log_auth_event("project.ws.disconnect", Json{{"projectKey", claims_.project_key}, {"clientId", claims_.client_id},
	                                             {"connectionId", connection_id_}});
}
} // namespace cr::app::front

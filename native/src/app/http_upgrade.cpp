// HttpSession の WebSocket upgrade: 資格情報を worker で確かめてから、接続を WebSocket の側へ引き渡す。
#include "app/http_session.hpp"

#include <exception>
#include <utility>

#include <boost/asio/post.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>

#include "app/auth_http.hpp"
#include "app/project_dispatch.hpp"
#include "app/ws_project_session.hpp"
#include "app/ws_user_session.hpp"
#include "core/client_ip.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"
#include "core/ws_protocol.hpp"
#include "lapilli/url.hpp"

namespace cr::app::front {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;

void HttpSession::handle_upgrade(Request req) {
	const Config& config = server_->deps.config;
	const std::string target(req.target());
	const auto qpos = target.find('?');
	const std::string path = target.substr(0, qpos);
	if (path == "/ws/project") {
		handle_project_upgrade(std::move(req));
		return;
	}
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

void HttpSession::handle_project_upgrade(Request req) {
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

void HttpSession::finish_upgrade(Request req, const std::optional<SessionStore::WsAuth>& auth, bool failed,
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
} // namespace cr::app::front

// WebSocket の upgrade: 資格情報を worker で確かめてから、接続を WebSocket として開く。
#include "app/http_routes.hpp"

#include <exception>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <boost/asio/post.hpp>

#include "app/auth_http.hpp"
#include "app/composite.hpp"
#include "app/project_dispatch.hpp"
#include "app/session_store.hpp"
#include "app/ws_composite_session.hpp"
#include "app/ws_project_session.hpp"
#include "app/ws_user_session.hpp"
#include "core/jwt.hpp"
#include "core/log.hpp"
#include "core/time.hpp"
#include "core/ws_protocol.hpp"
#include "lapilli/url.hpp"

namespace cr::app::front {

namespace asio = boost::asio;

namespace {

lapilli::url::QueryList query_of(const Request& request) {
	return request.query.empty() ? lapilli::url::QueryList{} : lapilli::url::parse_query(request.query);
}

/** /auth: 認証の結果 (無ければゲスト) で接続を開く。worker。 */
void finish_upgrade(const std::shared_ptr<WsServer::Impl>& server, const lapilli::http::Responder& responder,
                    const std::optional<SessionStore::WsAuth>& auth, bool failed, const std::optional<std::string>& ip,
                    const std::optional<std::string>& echo) {
	if (failed) {
		// DB / Redis の障害は 503 (資格情報を捨てさせない)。
		responder.send(text_response(503, "Service unavailable"));
		return;
	}
	WsSession::Identity identity;
	identity.ip = ip;
	if (auth) {
		identity.user_id = auth->user_id;
		identity.session_id = auth->session_id;
	} else {
		const std::string source = ip.value_or("anon");
		if (!server->guests.acquire(source)) {
			responder.send(text_response(429, "Too many guest connections"));
			return;
		}
		identity.is_guest = true;
		identity.guest_source = source;
		identity.session_id = "guest_" + random_uuid();
	}
	std::make_shared<WsSession>(server, std::move(identity))->open(responder, echo);
}

// /ws/project: project トークン (bearer subprotocol か ?token=) を worker で検証し、合わなければ 401。
void handle_project_upgrade(const std::shared_ptr<WsServer::Impl>& server, const Request& request,
                            const lapilli::http::Responder& responder) {
	const auto query = query_of(request);
	const auto proto = core::ws::parse_auth_protocol(header_or_empty(request, "sec-websocket-protocol"));
	std::optional<std::string> token;
	if (const auto it = proto.creds.find("bearer"); it != proto.creds.end()) token = it->second;
	else token = lapilli::url::query_get(query, "token");
	const auto ip = client_ip(server->deps.config, request);
	asio::post(server->pool(), [server, responder, token, ip, echo = proto.echo] {
		std::optional<ProjectClaims> claims;
		bool failed = false;
		try {
			claims = resolve_project_auth(server->deps.db, server->deps.config, token, core::now_ms() / 1000);
		} catch (const std::exception& e) {
			core::log::error(std::string("[project-ws] upgrade auth failed: ") + e.what());
			failed = true;
		}
		if (failed) {
			// DB の障害は 503 (Node 版は 401 にしていた。PORTING.md §4)。
			responder.send(text_response(503, "Service unavailable"));
			return;
		}
		if (!claims) {
			Json event{{"error", token ? "invalid or expired project token" : "missing project token"}};
			if (ip) event["ip"] = *ip;
			log_auth_event("project.ws.rejected", event);
			responder.send(text_response(401, "Invalid project token"));
			return;
		}
		std::make_shared<ProjectWsSession>(server, *claims, ip)->open(responder, echo);
	});
}

/** /auth/composite-ws: ticket (subprotocol か ?ticket=) を worker で確かめてから開く。合わなければ 401。 */
void handle_composite_upgrade(const std::shared_ptr<WsServer::Impl>& server, const Request& request,
                              const lapilli::http::Responder& responder) {
	const auto proto = core::ws::parse_auth_protocol(header_or_empty(request, "sec-websocket-protocol"));
	std::string ticket;
	if (const auto it = proto.creds.find("ticket"); it != proto.creds.end()) ticket = it->second;
	else ticket = lapilli::url::query_get(query_of(request), "ticket").value_or("");
	asio::post(server->pool(), [server, responder, ticket, echo = proto.echo] {
		auto& deps = server->deps;
		AuthDeps auth{deps.db, deps.sessions, deps.config, &deps.projects};
		bool valid = false;
		try {
			valid = composite::valid_ticket(auth, ticket);
		} catch (const std::exception& e) {
			core::log::error(std::string("[composite-ws] upgrade auth failed: ") + e.what());
			responder.send(text_response(503, "Service unavailable"));
			return;
		}
		if (!valid) {
			responder.send(text_response(401, "Invalid or expired ticket"));
			return;
		}
		std::make_shared<CompositeWsSession>(server, ticket)->open(responder, echo);
	});
}

} // namespace

void handle_upgrade(const std::shared_ptr<WsServer::Impl>& server, Request&& request, lapilli::http::Responder responder) {
	const Config& config = server->deps.config;
	if (request.path == "/auth/composite-ws") {
		handle_composite_upgrade(server, request, responder);
		return;
	}
	if (request.path == "/ws/project") {
		handle_project_upgrade(server, request, responder);
		return;
	}
	if (request.path != "/auth") {
		// 未知のパスへの upgrade は 404 で断る (PORTING.md §4)。
		Response res = json_response(config, 404, Json{{"error", "Not found"}});
		res.close = true;
		responder.send(std::move(res));
		return;
	}
	const auto query = query_of(request);
	const auto proto = core::ws::parse_auth_protocol(header_or_empty(request, "sec-websocket-protocol"));
	std::optional<std::string> token;
	std::optional<std::string> session_id;
	if (const auto it = proto.creds.find("bearer"); it != proto.creds.end()) token = it->second;
	else token = lapilli::url::query_get(query, "token");
	if (const auto it = proto.creds.find("session"); it != proto.creds.end()) session_id = it->second;
	else session_id = lapilli::url::query_get(query, "session_id");
	if (token && token->size() > core::jwt::max_token_bytes) token.reset();
	const auto ip = client_ip(config, request);
	asio::post(server->pool(), [server, responder = std::move(responder), token, session_id, ip, echo = proto.echo] {
		std::optional<SessionStore::WsAuth> auth;
		bool failed = false;
		try {
			auth = server->deps.sessions.resolve_ws_auth(token, session_id);
		} catch (const std::exception& e) {
			core::log::error(std::string("[ws] upgrade auth failed: ") + e.what());
			failed = true;
		}
		finish_upgrade(server, responder, auth, failed, ip, echo);
	});
}

} // namespace cr::app::front

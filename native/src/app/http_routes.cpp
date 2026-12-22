#include "app/http_routes.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <boost/asio/post.hpp>

#include "app/auth_http.hpp"
#include "app/mfa.hpp"
#include "core/time.hpp"
#include "lapilli/http/common.hpp"

namespace cr::app::front {

namespace asio = boost::asio;

namespace {

/** worker を使わずに答えられる経路 (CORS の事前確認・公開鍵・health)。それ以外は 404。 */
Response handle_http(const Config& config, const Request& request) {
	if (request.method == "OPTIONS") {
		Response res;
		res.status = 204;
		res.headers.emplace_back("Access-Control-Allow-Origin", config.frontend_url);
		res.headers.emplace_back("Access-Control-Allow-Methods", "GET, POST, PUT, DELETE, OPTIONS");
		res.headers.emplace_back("Access-Control-Allow-Headers",
		                         "Content-Type, Authorization, X-Cernere-Action-Proof, X-Cernere-Rotation-Id, X-Cernere-Step-Up");
		res.headers.emplace_back("Access-Control-Allow-Credentials", "true");
		return res;
	}
	if (request.method == "GET" && request.path == "/.well-known/cernere-public-key") {
		Response res = json_response(config, 200, public_keys_body(config));
		res.headers.emplace_back("Cache-Control", "public, max-age=600");
		return res;
	}
	if (request.method == "GET" && request.path == "/health") {
		Json body = Json::object();
		body["status"] = "ok";
		body["service"] = "cernere";
		body["version"] = config.version;
		body["timestamp"] = core::to_iso8601(core::now_ms());
		return json_response(config, 200, body);
	}
	return json_response(config, 404, Json{{"error", "Not found"}});
}

// POST /api/auth/:action (1 階層) と /api/auth/exchange/self・/api/auth/code/exchange。それ以外の /api/auth/... は別の受け口 (未移植は 404)。
std::optional<std::string> auth_action(const Request& request) {
	if (request.method != "POST") return std::nullopt;
	constexpr std::string_view prefix = "/api/auth/";
	if (request.path.rfind(prefix, 0) != 0) return std::nullopt;
	std::string action = request.path.substr(prefix.size());
	if (action.empty()) return std::nullopt;
	if (action.find('/') != std::string::npos && action != "exchange/self" && action != "code/exchange") return std::nullopt;
	return action;
}

// /api/auth/mfa/* (http/mfa-routes.ts): GET status と POST の決まった action だけ。
std::optional<std::string> mfa_action(const Request& request) {
	constexpr std::string_view prefix = "/api/auth/mfa/";
	if (request.path.rfind(prefix, 0) != 0) return std::nullopt;
	std::string action = request.path.substr(prefix.size());
	if (request.method == "GET") return action == "status" ? std::optional<std::string>(action) : std::nullopt;
	if (request.method != "POST") return std::nullopt;
	static const std::array<std::string_view, 12> posts = {"send-code", "verify", "onsite/start", "manage/begin", "manage/verify",
	                                                        "manage/send-code", "totp/setup", "totp/enable", "totp/disable",
	                                                        "email/setup", "email/enable", "email/disable"};
	if (std::find(posts.begin(), posts.end(), action) == posts.end()) return std::nullopt;
	return action;
}

void handle_mfa(const std::shared_ptr<WsServer::Impl>& server, Request&& request, std::string action,
                const lapilli::http::Responder& responder) {
	auto ip = client_ip(server->deps.config, request);
	auto shared = std::make_shared<Request>(std::move(request));
	asio::post(server->pool(), [server, shared, action = std::move(action), ip = std::move(ip), responder] {
		auto& deps = server->deps;
		MfaDeps mfa{deps.db, deps.redis, deps.config, deps.mail};
		const MfaHttpReply reply = run_mfa_route(mfa, action, shared->method == "POST", shared->body,
		                                         header_or_empty(*shared, "authorization"),
		                                         header_or_empty(*shared, "x-cernere-action-proof"), ip);
		Response res = json_response(deps.config, reply.status, reply.body);
		res.headers.emplace_back("Cache-Control", "no-store");
		responder.send(std::move(res));
	});
}

// action が空なら GET /api/auth/me。
void handle_auth(const std::shared_ptr<WsServer::Impl>& server, Request&& request, std::string action,
                 const lapilli::http::Responder& responder) {
	AuthRequestCtx ctx;
	ctx.ip = client_ip(server->deps.config, request);
	ctx.user_agent = header_or_empty(request, "user-agent");
	ctx.action_proof = header_or_empty(request, "x-cernere-action-proof");
	ctx.origin = header_or_empty(request, "origin");
	auto shared = std::make_shared<Request>(std::move(request));
	asio::post(server->pool(), [server, shared, action = std::move(action), ctx = std::move(ctx), responder] {
		AuthDeps deps{server->deps.db, server->deps.sessions, server->deps.config, &server->deps.projects};
		const std::string auth_header = header_or_empty(*shared, "authorization");
		const HttpReply reply = action.empty() ? run_me_get(deps, auth_header) : run_auth_route(deps, action, shared->body, auth_header, ctx);
		Response res = json_response(server->deps.config, reply.status, reply.body);
		// 資格情報を返す応答なので共有キャッシュに残させない (Node 版はこの経路に付けていなかった)。
		res.headers.emplace_back("Cache-Control", "no-store");
		for (const auto& [name, value] : reply.headers) lapilli::http::set_header(res.headers, name, value);
		for (const auto& cookie : reply.cookies) res.headers.emplace_back("Set-Cookie", cookie);
		responder.send(std::move(res));
	});
}

} // namespace

void handle_request(const std::shared_ptr<WsServer::Impl>& server, Request&& request, lapilli::http::Responder responder) {
	if (request.upgrade) {
		handle_upgrade(server, std::move(request), std::move(responder));
		return;
	}
	if (auto action = auth_action(request)) {
		handle_auth(server, std::move(request), std::move(*action), responder);
		return;
	}
	if (auto action = mfa_action(request)) {
		handle_mfa(server, std::move(request), std::move(*action), responder);
		return;
	}
	if (request.method == "GET" && request.path == "/api/auth/me") {
		handle_auth(server, std::move(request), std::string(), responder);
		return;
	}
	responder.send(handle_http(server->deps.config, request));
}

} // namespace cr::app::front

// Domain: websocket-transport
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 3. 外から届く受け口の一覧 (移植の単位) / 3.1 HTTP
#include "app/http_routes.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <boost/asio/post.hpp>

#include "app/auth_http.hpp"
#include "app/chain_service.hpp"
#include "app/mfa.hpp"
#include "app/glab.hpp"
#include "app/oauth_link.hpp"
#include "app/oidc_http.hpp"
#include "app/oidc_keys.hpp"
#include "app/screens.hpp"
#include "app/vob.hpp"
#include "app/workload.hpp"
#include "core/client_ip.hpp"
#include "core/time.hpp"
#include "lapilli/http/common.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"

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
		                         "Content-Type, Authorization, X-Cernere-Action-Proof, X-Cernere-Rotation-Id, X-Cernere-Step-Up, X-Cernere-Chain-Key");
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
	// サービスをまたいで同じ形の生存の確認 (AIFormat RULE_SRE §2)。service は起動定義の code。/health は今までの呼び出し元のために残す。
	// 公開面 (frontend の中継) には出さない。
	if (request.method == "GET" && request.path == "/api/health") {
		return json_response(config, 200, Json{{"ok", true}, {"service", "cernere"}, {"version", config.version}});
	}
	return json_response(config, 404, Json{{"error", "Not found"}});
}

/** 1 つの経路。path が合えば action の名前で run_auth_route に渡す。 */
struct RouteView {
	std::string_view method;
	std::string_view path;
	std::string_view action;
};

// 決まった 1 本の経路 (app.ts の登録順に依らない。同じ method + path は 1 行だけ)。
constexpr auto routes = std::to_array<RouteView>({
    {"GET", "/api/consent/ticket", "consent/ticket"},
    {"POST", "/api/consent/decide", "consent/decide"},
    {"POST", "/api/auth/composite-onsite/available", "composite-onsite/available"},
    {"POST", "/api/auth/composite-onsite/begin", "composite-onsite/begin"},
    {"POST", "/api/auth/composite-onsite/finish", "composite-onsite/finish"},
    {"POST", "/api/mfa/onsite/attestations", "venue/mfa"},
    {"GET", "/api/auth/venue-registration/status", "venue/status"},
    {"POST", "/api/auth/venue-registration/start", "venue/start"},
    {"POST", "/api/auth/venue-registration/attestations", "venue/attestations"},
    {"GET", "/api/admin/projects/schema-export", "admin/schema-export"},
    {"GET", "/api/auth/composite/allowed-origins", "public/composite-origins"},
    {"GET", "/api/admin/onsite-kiosks", "kiosk/list"},
    {"POST", "/api/admin/onsite-kiosks", "kiosk/register"},
    {"GET", "/api/identity/roster", "identity/roster"},
    {"GET", "/api/auth/passkey/export", "identity/passkey-export"},
    {"GET", "/api/identity/face-consent/policy", "identity/face-consent/policy"},
    {"GET", "/api/identity/face-consent/status", "identity/face-consent/status"},
    {"GET", "/api/identity/face-consents", "identity/face-consents"},
    {"GET", "/api/identity/face-revocations", "identity/face-revocations"},
    {"POST", "/api/identity/face-consent", "identity/face-consent"},
    {"POST", "/api/identity/face-consent/revoke", "identity/face-consent/revoke"},
    {"DELETE", "/api/identity/face-consent", "identity/withdraw"},
});

/** prefix の後ろの 1 階層の名前。空・さらに下の階層なら nullopt。 */
std::optional<std::string> single_segment(std::string_view path, std::string_view prefix) {
	if (!path.starts_with(prefix)) return std::nullopt;
	const auto name = path.substr(prefix.size());
	if (name.empty() || name.find('/') != std::string_view::npos) return std::nullopt;
	return std::string(name);
}

// POST /api/auth/:action (1 階層)・/api/auth/{exchange/self,code/exchange}・/api/auth/{service,device,…}/:action。
// それ以外の /api/auth/... は別の受け口 (未移植は 404)。
std::optional<std::string> auth_action(std::string_view path) {
	constexpr std::string_view prefix = "/api/auth/";
	if (auto action = single_segment(path, prefix)) return action;
	if (path == "/api/auth/exchange/self" || path == "/api/auth/code/exchange") return std::string(path.substr(prefix.size()));
	for (const std::string_view group : {"service/", "device/", "composite/", "action/", "passkey/"}) {
		if (auto action = single_segment(path, std::string(prefix) + std::string(group))) return std::string(group) + *action;
	}
	return std::nullopt;
}

// POST /api/admin/onsite-kiosks/:id/revoke
std::optional<std::string> kiosk_revoke(std::string_view path) {
	constexpr std::string_view suffix = "/revoke";
	if (!path.ends_with(suffix)) return std::nullopt;
	const auto id = single_segment(path.substr(0, path.size() - suffix.size()), "/api/admin/onsite-kiosks/");
	return id ? std::optional<std::string>("kiosk/revoke/" + *id) : std::nullopt;
}

/** run_auth_route が受け持つ経路の action。無ければ nullopt。 */
std::optional<std::string> routed_action(const Request& request) {
	const std::string_view path = request.path;
	for (const auto& route : routes) {
		if (request.method == route.method && path == route.path) return std::string(route.action);
	}
	if (request.method != "POST") return std::nullopt;
	if (auto action = kiosk_revoke(path)) return action;
	if (auto action = single_segment(path, "/api/federation/")) return "federation/" + *action;
	return auth_action(path);
}

// /api/auth/mfa/* (http/mfa-routes.ts): GET status と POST の決まった action だけ。
std::optional<std::string> mfa_action(const Request& request) {
	constexpr std::string_view prefix = "/api/auth/mfa/";
	if (request.path.rfind(prefix, 0) != 0) return std::nullopt;
	std::string action = request.path.substr(prefix.size());
	if (request.method == "GET") return action == "status" ? std::optional<std::string>(action) : std::nullopt;
	if (request.method != "POST") return std::nullopt;
	static const std::array<std::string_view, 7> posts = {"verify", "onsite/start", "manage/begin", "manage/verify",
	                                                       "totp/setup", "totp/enable", "totp/disable"};
	if (std::find(posts.begin(), posts.end(), action) == posts.end()) return std::nullopt;
	return action;
}

void handle_mfa(const std::shared_ptr<WsServer::Impl>& server, Request&& request, std::string action,
                const lapilli::http::Responder& responder) {
	auto ip = client_ip(server->deps.config, request);
	auto shared = std::make_shared<Request>(std::move(request));
	asio::post(server->pool(), [server, shared, action = std::move(action), ip = std::move(ip), responder] {
		auto& deps = server->deps;
		MfaDeps mfa{deps.db, deps.redis, deps.config};
		const MfaHttpReply reply = run_mfa_route(mfa, action, shared->method == "POST", shared->body,
		                                         header_or_empty(*shared, "authorization"),
		                                         header_or_empty(*shared, "x-cernere-action-proof"), ip);
		Response res = json_response(deps.config, reply.status, reply.body);
		res.headers.emplace_back("Cache-Control", "no-store");
		responder.send(std::move(res));
	});
}

/** 要求のヘッダから、認証の経路が使う接続元の情報を作る。 */
AuthRequestCtx auth_context(const Config& config, const Request& request) {
	AuthRequestCtx ctx;
	ctx.ip = client_ip(config, request);
	// 端末の証明は転送元の IP に結び付くので、信頼するプロキシが 1 つだけ付けた値に限る。
	const auto forwarded = std::count_if(request.headers.begin(), request.headers.end(), [](const auto& header) {
		return lapilli::text::ascii_iequals(header.first, "cf-connecting-ip");
	});
	if (forwarded <= 1) {
		const std::string cf = header_or_empty(request, "cf-connecting-ip");
		ctx.device_ip = core::resolve_client_ip(request.remote_address,
		                                        cf.empty() ? std::nullopt : std::optional<std::string_view>(cf), config.trusted_proxies, true);
	}
	ctx.user_agent = header_or_empty(request, "user-agent");
	ctx.action_proof = header_or_empty(request, "x-cernere-action-proof");
	ctx.origin = header_or_empty(request, "origin");
	if (const auto host = lapilli::url::parse("https://" + header_or_empty(request, "host"))) ctx.hostname = host->hostname;
	ctx.cookie_header = header_or_empty(request, "cookie");
	ctx.rotation_id = header_or_empty(request, "x-cernere-rotation-id");
	ctx.query = request.query;
	return ctx;
}

// action が空なら GET /api/auth/me。
void handle_auth(const std::shared_ptr<WsServer::Impl>& server, Request&& request, std::string action,
                 const lapilli::http::Responder& responder) {
	AuthRequestCtx ctx = auth_context(server->deps.config, request);
	// GET の ticket は本文の代わりに query で届く。
	if (action == "consent/ticket") request.body = lapilli::url::query_get(lapilli::url::parse_query(request.query), "ticket").value_or("");
	auto shared = std::make_shared<Request>(std::move(request));
	asio::post(server->pool(), [server, shared, action = std::move(action), ctx = std::move(ctx), responder] {
		AuthDeps deps{server->deps.db, server->deps.sessions, server->deps.config, &server->deps.projects,
		              &server->deps.registry, server->deps.external};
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

/** GET /auth/<provider>/<login|callback>: 画面へ戻す 302 だけを返す。 */
void handle_oauth(const std::shared_ptr<WsServer::Impl>& server, const Request& request, const lapilli::http::Responder& responder) {
	asio::post(server->pool(), [server, path = request.path, ctx = auth_context(server->deps.config, request), responder] {
		AuthDeps deps{server->deps.db, server->deps.sessions, server->deps.config, &server->deps.projects,
		              &server->deps.registry, server->deps.external};
		auto redirect = oauth_link::handle(deps, path, ctx);
		Response res;
		res.status = 302;
		res.headers = {{"Location", std::move(redirect.location)}, {"Cache-Control", "no-store"}};
		for (auto& cookie : redirect.cookies) res.headers.emplace_back("Set-Cookie", std::move(cookie));
		responder.send(std::move(res));
	});
}

void handle_oidc_request(const std::shared_ptr<WsServer::Impl>& server, Request&& request, const lapilli::http::Responder& responder) {
	auto shared = std::make_shared<Request>(std::move(request));
	asio::post(server->pool(), [server, shared, responder] {
		static const OidcKeys disabled;
		auto& deps = server->deps;
		oidc::Provider provider{deps.db, deps.redis, deps.config, deps.oidc_keys != nullptr ? *deps.oidc_keys : disabled};
		responder.send(handle_oidc(provider, deps.sessions, *shared));
	});
}

/** 外のサービスとの連携の経路 (V.O.B の Discord・GLab の GitHub)。成功は 200 の JSON、失敗は {error} だけ。 */
using Integration = Json (*)(const ServerDeps& deps, const Request& request);

Integration integration_for(const Request& request) {
	if (request.method == "POST" && request.path == "/api/discord/vob/interactions") {
		return [](const ServerDeps& d, const Request& r) {
			return vob::interactions(d.db, d.config, d.external, header_or_empty(r, "x-signature-ed25519"), header_or_empty(r, "x-signature-timestamp"), r.body);
		};
	}
	if (request.method == "GET" && request.path == "/api/vob/shared-members") {
		return [](const ServerDeps& d, const Request& r) { return vob::shared_members(d.db, d.config, header_or_empty(r, "authorization")); };
	}
	if (request.method == "POST" && request.path == "/api/glab/github/webhook") {
		return [](const ServerDeps& d, const Request& r) {
			return glab::webhook(d.db, d.config, d.glab, header_or_empty(r, "x-hub-signature-256"), header_or_empty(r, "x-github-event"), r.body);
		};
	}
	return nullptr;
}

void handle_integration(const std::shared_ptr<WsServer::Impl>& server, Integration run, Request&& request, const lapilli::http::Responder& responder) {
	auto shared = std::make_shared<Request>(std::move(request));
	asio::post(server->pool(), [server, run, shared, responder] {
		const auto& deps = server->deps;
		Response res;
		try {
			res = json_response(deps.config, 200, run(deps, *shared));
		} catch (const std::exception& error) {
			const auto failure = classify_error(error, deps.config.is_development);
			res = json_response(deps.config, failure.status, Json{{"error", failure.message}});
		}
		res.headers.emplace_back("Cache-Control", "no-store");
		responder.send(std::move(res));
	});
}

/** 画面から始めるチェーン。答えは、受付の時計か仕事のスレッドから、規定時間の中で届く。 */
void handle_chain(const std::shared_ptr<WsServer::Impl>& server, Request&& request, const lapilli::http::Responder& responder) {
	auto context = auth_context(server->deps.config, request);
	auto shared = std::make_shared<Request>(std::move(request));
	asio::post(server->pool(), [server, shared, context = std::move(context), responder] {
		server->deps.chains->handle(*shared, context, [server, responder](portus::ChainHttpAnswer answer) {
			Response res = json_response(server->deps.config, answer.status, nullptr);
			res.body = std::move(answer.body);
			res.headers.emplace_back("Cache-Control", "no-store");
			responder.send(std::move(res));
		});
	});
}

} // namespace

void handle_request(const std::shared_ptr<WsServer::Impl>& server, Request&& request, lapilli::http::Responder responder) {
	if (request.upgrade) {
		handle_upgrade(server, std::move(request), std::move(responder));
		return;
	}
	if (is_oidc_path(request)) {
		handle_oidc_request(server, std::move(request), responder);
		return;
	}
	if (request.method == "GET" && oauth_link::is_route(request.path)) {
		handle_oauth(server, request, responder);
		return;
	}
	if (workload::is_route(request)) {
		responder.send(workload::refuse_plain(server->deps.config));
		return;
	}
	if (const auto integration = integration_for(request)) {
		handle_integration(server, integration, std::move(request), responder);
		return;
	}
	if (server->deps.chains != nullptr && server->deps.chains->owns(request)) {
		handle_chain(server, std::move(request), responder);
		return;
	}
	if (auto action = routed_action(request)) {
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

void handle_screen_request(const std::shared_ptr<WsServer::Impl>& server, Request&& request, lapilli::http::Responder responder) {
	const auto route = screens::route_of(request);
	if (route == screens::Route::service) return handle_request(server, std::move(request), std::move(responder));
	if (route == screens::Route::malformed || route == screens::Route::hidden) {
		responder.send(route == screens::Route::hidden ? text_response(404, "Not found") : text_response(400, "Bad request"));
		return;
	}
	auto shared = std::make_shared<Request>(std::move(request));
	if (route == screens::Route::part) {
		asio::post(server->pool(), [server, shared, responder = std::move(responder)] {
			static const OidcKeys disabled;
			auto& deps = server->deps;
			const screens::Desk::Services services{{deps.db, deps.sessions, deps.config, &deps.projects, &deps.registry, deps.external},
			                                       deps.dispatcher, deps.registry, deps.oidc_keys != nullptr ? *deps.oidc_keys : disabled, deps.redis};
			responder.send(screens::Site::part(services, *shared, auth_context(deps.config, *shared)));
		});
		return;
	}
	if (!server->deps.screens->may_wait(*shared)) {
		responder.send(server->deps.screens->answer(*shared));
		return;
	}
	asio::post(server->pool(), [server, shared, responder = std::move(responder)] { responder.send(server->deps.screens->answer(*shared)); });
}

} // namespace cr::app::front

#include "app/http_session.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <string_view>
#include <utility>

#include <boost/asio/dispatch.hpp>
#include <boost/asio/post.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket/rfc6455.hpp>

#include "app/auth_http.hpp"
#include "app/mfa.hpp"
#include "core/client_ip.hpp"
#include "core/time.hpp"

namespace cr::app::front {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;

HttpSession::HttpSession(std::shared_ptr<WsServer::Impl> server, std::unique_ptr<ConnectionSlot> slot, tcp::socket&& socket)
    : server_(std::move(server)), slot_(std::move(slot)), stream_(std::move(socket)) {}

HttpSession::~HttpSession() {
	if (live_id_ != 0) server_->untrack(live_id_);
}

void HttpSession::start() {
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

void HttpSession::do_read() {
	parser_.emplace();
	parser_->header_limit(static_cast<std::uint32_t>(server_->limits.http_header_bytes));
	parser_->body_limit(server_->limits.http_body_bytes);
	stream_.expires_after(std::chrono::seconds(30));
	http::async_read(stream_, buffer_, *parser_, beast::bind_front_handler(&HttpSession::on_read, shared_from_this()));
}

void HttpSession::on_read(beast::error_code ec, std::size_t) {
	if (ec == http::error::end_of_stream) return shutdown();
	if (ec == http::error::header_limit) return write(text_response(http::status::request_header_fields_too_large, "Header too large", 11));
	if (ec == http::error::body_limit) return write(text_response(http::status::payload_too_large, "Payload too large", 11));
	if (ec) return;
	Request req = parser_->release();
	if (websocket::is_upgrade(req)) return handle_upgrade(std::move(req));
	if (auto action = auth_action(req)) return handle_auth(std::move(req), std::move(*action));
	if (auto action = mfa_action(req)) return handle_mfa(std::move(req), std::move(*action));
	const std::string target(req.target());
	const bool me_get = req.method() == http::verb::get && target.substr(0, target.find('?')) == "/api/auth/me";
	if (me_get) return handle_auth(std::move(req), std::string());
	return write(handle_http(req));
}

Response HttpSession::handle_http(const Request& req) {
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

std::optional<std::string> HttpSession::auth_action(const Request& req) {
	if (req.method() != http::verb::post) return std::nullopt;
	const std::string target(req.target());
	const std::string path = target.substr(0, target.find('?'));
	constexpr std::string_view prefix = "/api/auth/";
	if (path.rfind(prefix, 0) != 0) return std::nullopt;
	std::string action = path.substr(prefix.size());
	if (action.empty()) return std::nullopt;
	if (action.find('/') != std::string::npos && action != "exchange/self" && action != "code/exchange") return std::nullopt;
	return action;
}

std::optional<std::string> HttpSession::mfa_action(const Request& req) {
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

void HttpSession::handle_mfa(Request req, std::string action) {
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

void HttpSession::handle_auth(Request req, std::string action) {
	const Config& config = server_->deps.config;
	AuthRequestCtx ctx;
	const std::string cf(req["cf-connecting-ip"]);
	ctx.ip = core::resolve_client_ip(peer_address(stream_.socket()),
	                                 cf.empty() ? std::nullopt : std::optional<std::string_view>(cf), config.trusted_proxies);
	ctx.user_agent = std::string(req[http::field::user_agent]);
	ctx.action_proof = std::string(req["x-cernere-action-proof"]);
	ctx.origin = std::string(req[http::field::origin]);
	auto self = shared_from_this();
	auto request = std::make_shared<Request>(std::move(req));
	asio::post(server_->pool(), [self, request, action = std::move(action), ctx = std::move(ctx)] {
		AuthDeps deps{self->server_->deps.db, self->server_->deps.sessions, self->server_->deps.config, &self->server_->deps.projects};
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

void HttpSession::write(Response res) {
	auto sp = std::make_shared<Response>(std::move(res));
	http::async_write(stream_, *sp, [self = shared_from_this(), sp](beast::error_code ec, std::size_t) {
		if (ec) return;
		if (!sp->keep_alive()) return self->shutdown();
		self->do_read();
	});
}

void HttpSession::shutdown() {
	beast::error_code ec;
	stream_.socket().shutdown(tcp::socket::shutdown_send, ec);
}
} // namespace cr::app::front

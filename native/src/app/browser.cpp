// Domain: web-frontend
#include "app/browser.hpp"

#include <algorithm>
#include <array>
#include <set>
#include <stdexcept>
#include <utility>

#include <boost/asio/post.hpp>

#include "app/auth_http.hpp"
#include "app/oidc_keys.hpp"
#include "core/client_ip.hpp"
#include "core/log.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"

namespace cr::app::front {

using namespace std::literals;

namespace {

constexpr std::size_t max_target_bytes = 4096;
constexpr auto policy_lifetime = 60s;

bool header_missing(const Response& r, std::string_view name) {
	return std::ranges::none_of(r.headers, [name](const auto& header) { return lapilli::text::ascii_iequals(header.first, name); });
}

/** どの応答にも付ける。Cross-Origin-Opener-Policy は付けない: 別の窓で開いたログインが、開いた側へ結果を返せなくなる。 */
Response secured(Response r) {
	r.headers.emplace_back("Strict-Transport-Security", "max-age=31536000");
	r.headers.emplace_back("Referrer-Policy", "strict-origin-when-cross-origin");
	r.headers.emplace_back("X-Content-Type-Options", "nosniff");
	if (header_missing(r, "Content-Security-Policy")) r.headers.emplace_back("Content-Security-Policy", "frame-ancestors 'none'");
	return r;
}

Response refusal(int status, std::string body) {
	auto r = Response::text(status, std::move(body), "text/plain; charset=utf-8");
	r.headers.emplace_back("Cache-Control", "no-store");
	return secured(std::move(r));
}

/** 覚えた CSP が古ければ読み直す。DB を待つ間は mutex を持たない (ほかの要求を止めない)。 */
std::string policy_for(const Browser& site, const ServerDeps& deps) {
	{
		const std::lock_guard lock(site.mutex);
		if (std::chrono::steady_clock::now() < site.expires) return site.policy;
	}
	AuthDeps auth{deps.db, deps.sessions, deps.config};
	const auto reply = handle_auth_route(auth, "public/composite-origins", "", "", {});
	if (reply.status != 200) throw std::runtime_error("the list of embedding origins answered " + std::to_string(reply.status));
	auto policy = embedding_policy(reply.body.at("origins"));
	const std::lock_guard lock(site.mutex);
	site.policy = policy;
	site.expires = std::chrono::steady_clock::now() + policy_lifetime;
	return policy;
}

} // namespace

bool browser_target(std::string_view target) {
	if (!target.starts_with('/') || target.starts_with("//") || target.size() > max_target_bytes || target.contains('#')) return false;
	if (std::ranges::any_of(target, [](unsigned char c) { return c <= 32 || c == 127 || c == '\\'; })) return false;
	// 区切りや NUL を隠した書き方は、パスでは受けない。クエリでは正しい書き方なので通す (origin=https%3A%2F%2F…)。
	const auto path = target.substr(0, target.find('?'));
	for (auto at = path.find('%'); at != std::string_view::npos; at = path.find('%', at + 1)) {
		const auto code = path.substr(at + 1, 2);
		if (code == "00" || lapilli::text::ascii_iequals(code, "2f") || lapilli::text::ascii_iequals(code, "5c")) return false;
	}
	const auto url = lapilli::url::parse("http://localhost" + std::string(target));
	return url && url->pathname == path;
}

bool public_api(std::string_view path) {
	if (path == "/api/health") return false;
	for (const auto prefix : {"/api"sv, "/auth"sv, "/ws/project"sv, "/.well-known"sv}) {
		if (path == prefix || (path.starts_with(prefix) && path[prefix.size()] == '/')) return true;
	}
	// /oidc/consent は画面なので、/oidc の下は名前で分ける。
	constexpr std::array endpoints{"/oidc/authorize"sv, "/oidc/token"sv, "/oidc/userinfo"sv, "/oidc/register"sv, "/oidc/introspect"sv, "/oidc/revoke"sv, "/oidc/mcp/refresh/challenge"sv};
	return std::ranges::contains(endpoints, path);
}

std::string embedding_policy(const Json& origins) {
	if (!origins.is_array()) throw std::runtime_error("missing origin list");
	std::string policy = "frame-ancestors 'self'";
	std::set<std::string> used;
	for (const auto& value : origins) {
		const auto& origin = value.get_ref<const std::string&>();
		const auto u = lapilli::url::parse(origin);
		if (!u || (u->protocol != "https:" && u->protocol != "http:") || u->origin() != origin ||
		    origin.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-.:[]/") != std::string::npos)
			throw std::runtime_error("invalid origin");
		if (used.insert(origin).second) policy += " " + origin;
	}
	return policy + "; object-src 'none'; base-uri 'self'";
}

void browser_request(const std::shared_ptr<const Browser>& site, const std::shared_ptr<WsServer::Impl>& server, Request&& request, lapilli::http::Responder responder) {
	const std::string path = request.path;
	const auto& method = request.method;
	// 本文を持たないはずの要求に本文が付いていたら、読み違えの元なので受けない。
	const bool bodyless = method == "GET" || method == "HEAD" || method == "DELETE" || method == "OPTIONS";
	if (!browser_target(request.target) || (bodyless && (!request.body.empty() || request.header("transfer-encoding")))) {
		responder.send(refusal(400, "Bad request"));
		return;
	}
	// 死活の応答は、同じ機械の管理だけが使う。
	if (path == "/api/health" || path == "/health" || (request.upgrade && path != "/auth" && path != "/auth/composite-ws" && path != "/ws/project")) {
		responder.send(refusal(404, "Not found"));
		return;
	}
	// 相手の IP は 1 つの正しい値だけを渡す。その値を信じるかは、経路の側が trusted_proxies と接続の相手で決める。
	const auto forwarded = [](const auto& h) { return lapilli::text::ascii_iequals(h.first, "cf-connecting-ip"); };
	const auto count = std::ranges::count_if(request.headers, forwarded);
	if (count > 1 || (count == 1 && !core::normalize_ip(header_or_empty(request, "cf-connecting-ip")))) std::erase_if(request.headers, forwarded);
	if (public_api(path)) {
		handle_request(server, std::move(request), std::move(responder));
		return;
	}
	const bool part = screens::is_part(path);
	if (part ? method != "POST" : method != "GET" && method != "HEAD") {
		auto r = refusal(405, "Method not allowed");
		r.headers.emplace_back("Allow", part ? "POST" : "GET, HEAD");
		responder.send(std::move(r));
		return;
	}
	boost::asio::post(server->pool(), [site, server, part, responder = std::move(responder), request = std::make_shared<const Request>(std::move(request))] {
		try {
			if (!part) {
				responder.send(secured(site->screens.answer(*request, [&] { return policy_for(*site, server->deps); })));
				return;
			}
			static const OidcKeys disabled;
			auto& deps = server->deps;
			const screens::Desk::Services services{{deps.db, deps.sessions, deps.config, &deps.projects, &deps.registry, deps.external},
			                                       deps.dispatcher, deps.registry, deps.oidc_keys != nullptr ? *deps.oidc_keys : disabled, deps.redis, site->owner_receiver};
			responder.send(secured(screens::Site::part(services, *request, auth_context(deps.config, *request))));
		} catch (const std::exception& error) {
			// 埋め込んでよい相手が分からない間は、画面を出さない。
			core::log::error(std::string("[browser] embedding policy unavailable: ") + error.what());
			responder.send(refusal(503, "Login embedding policy is temporarily unavailable"));
		}
	});
}

} // namespace cr::app::front

// Domain: web-frontend
#include "app/browser.hpp"

#include <algorithm>
#include <array>
#include <set>
#include <stdexcept>
#include <utility>

#include <boost/asio/post.hpp>

#include "app/auth_http.hpp"
#include "core/client_ip.hpp"
#include "core/log.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"

namespace cr::app::front {

using namespace std::literals;

namespace {

constexpr std::size_t max_target_bytes = 4096;
constexpr auto policy_lifetime = 60s;

Response page(int status, std::string body, std::string type = "text/plain; charset=utf-8", std::string policy = "frame-ancestors 'none'", std::string cache = "no-store") {
	auto r = Response::text(status, std::move(body), std::move(type));
	r.headers.emplace_back("Strict-Transport-Security", "max-age=31536000");
	r.headers.emplace_back("Referrer-Policy", "strict-origin-when-cross-origin");
	r.headers.emplace_back("X-Content-Type-Options", "nosniff");
	// Cross-Origin-Opener-Policy は付けない。別の窓で開いたログインが、開いた側へ結果を返せなくなる。
	r.headers.emplace_back("Content-Security-Policy", std::move(policy));
	r.headers.emplace_back("Cache-Control", std::move(cache));
	return r;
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

/** 名前に中身の印が付くファイルは変わらない。ほかは毎回確かめさせる。 */
std::string cache_for(std::string_view path, bool fallback) {
	if (!fallback && path == "/owner-config.js") return "no-store";
	if (!fallback && path.starts_with("/assets/")) return "public, max-age=31536000, immutable";
	return "no-cache";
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
		responder.send(page(400, "Bad request"));
		return;
	}
	// 死活の応答は、同じ機械の管理だけが使う。
	if (path == "/api/health" || path == "/health" || (request.upgrade && path != "/auth" && path != "/auth/composite-ws" && path != "/ws/project")) {
		responder.send(page(404, "Not found"));
		return;
	}
	if (public_api(path)) {
		// 相手の IP は 1 つの正しい値だけを渡す。その値を信じるかは、経路の側が trusted_proxies と接続の相手で決める。
		const auto forwarded = [](const auto& h) { return lapilli::text::ascii_iequals(h.first, "cf-connecting-ip"); };
		const auto count = std::ranges::count_if(request.headers, forwarded);
		if (count > 1 || (count == 1 && !core::normalize_ip(header_or_empty(request, "cf-connecting-ip")))) std::erase_if(request.headers, forwarded);
		handle_request(server, std::move(request), std::move(responder));
		return;
	}
	if (method != "GET" && method != "HEAD") {
		auto r = page(405, "Method not allowed");
		r.headers.emplace_back("Allow", "GET, HEAD");
		responder.send(std::move(r));
		return;
	}
	boost::asio::post(server->pool(), [site, server, responder = std::move(responder), path] {
		try {
			const auto policy = policy_for(*site, server->deps);
			auto found = site->files.find(path);
			const bool fallback = found == site->files.end() && !path.contains('%') && !path.substr(path.rfind('/') + 1).contains('.');
			if (fallback) found = site->files.find("/index.html");
			if (found == site->files.end()) {
				responder.send(page(404, "Not found", "text/plain; charset=utf-8", policy));
				return;
			}
			responder.send(page(200, found->second.data, found->second.type, policy, cache_for(path, fallback)));
		} catch (const std::exception& error) {
			// 埋め込んでよい相手が分からない間は、画面を出さない。
			core::log::error(std::string("[browser] embedding policy unavailable: ") + error.what());
			responder.send(page(503, "Login embedding policy is temporarily unavailable"));
		}
	});
}

} // namespace cr::app::front

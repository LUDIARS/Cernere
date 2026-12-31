// Domain: web-frontend
#include <algorithm>
#include <array>

#include "app/browser.hpp"
#include "lapilli/test/check.hpp"

using cr::app::Json;
using namespace cr::app::front;
namespace screens = cr::app::screens;

namespace {

constexpr std::array files{screens::File{"js/screen.js", "one"}, screens::File{"css/app.css", "two"}, screens::File{"static/favicon.svg", "<svg/>"}, screens::File{"README.md", "never"}};

Request get(std::string path, std::string cookie = {}) {
	Request request;
	request.method = "GET";
	request.path = std::move(path);
	if (!cookie.empty()) request.headers.emplace_back("Cookie", std::move(cookie));
	return request;
}
std::string header(const Response& response, std::string_view name) {
	const auto found = std::ranges::find(response.headers, name, [](const auto& entry) { return std::string_view(entry.first); });
	return found == response.headers.end() ? std::string() : found->second;
}

} // namespace

LAPILLI_TEST("Public HTTP routing: private health and unrelated endpoints never reach auth") {
	for (auto p : {"/api/auth/me", "/api/auth/composite/allowed-origins", "/auth", "/ws/project", "/.well-known/cernere-public-key", "/oidc/token", "/oidc/mcp/refresh/challenge"})
		LAPILLI_CHECK(public_api(p));
	for (auto p : {"/", "/health", "/api/health", "/apis", "/authz", "/ws/projectx", "/oidc/admin", "/oidc/consent", "/oidc/token/extra"}) LAPILLI_CHECK(!public_api(p));
}

LAPILLI_TEST("Request targets: hidden separators are refused in the path and allowed in the query") {
	for (auto p : {"/login?redirect=%3F", "/composite/login?origin=https%3A%2F%2Fservice.example&state=a", "/auth/google/callback?code=4%2F0Aa", "/a?b=%5C%00"}) LAPILLI_CHECK(browser_target(p));
	for (auto p : {"*", "//other/", "/x/../y", "/x/%2e/y", "/x%00", "/a%2Fb", "/a%2fb?c=d", "/a%5cb", "/a\\b", "/a#b", "/a?b=\\", "/a?b= c", "http://other/", ""}) LAPILLI_CHECK(!browser_target(p));
	LAPILLI_CHECK(!browser_target("/" + std::string(4096, 'a')));
}

LAPILLI_TEST("Embedding grant: empty is self, malformed fails closed, valid origins deduplicated") {
	LAPILLI_CHECK_EQ(embedding_policy(Json::array()), std::string("frame-ancestors 'self'; object-src 'none'; base-uri 'self'"));
	LAPILLI_CHECK_EQ(embedding_policy(Json::array({"https://a.invalid", "https://a.invalid"})), std::string("frame-ancestors 'self' https://a.invalid; object-src 'none'; base-uri 'self'"));
	LAPILLI_CHECK_THROWS_AS(embedding_policy(Json::object()), std::runtime_error);
	for (auto invalid : {"*", "https://a.invalid/", "https://user@a.invalid", "https://a.invalid;", "https://a.invalid\r\n", "data:text/plain,test"})
		LAPILLI_CHECK_THROWS_AS(embedding_policy(Json::array({invalid})), std::runtime_error);
}

LAPILLI_TEST("Built-in files: only listed names, forever under their own version and never under another") {
	const screens::Site site{files};
	const auto policy = [] { return std::string("frame-ancestors 'self'"); };
	const auto page = site.answer(get("/login"), policy).body;
	const auto at = page.find("/assets/");
	const auto version = page.substr(at, page.find("/css/", at) - at);
	LAPILLI_CHECK_EQ(site.answer(get(version + "/js/screen.js"), policy).body, std::string("one"));
	LAPILLI_CHECK(header(site.answer(get(version + "/css/app.css"), policy), "Cache-Control").contains("immutable"));
	LAPILLI_CHECK_EQ(header(site.answer(get("/assets/0123456789abcdef/js/screen.js"), policy), "Cache-Control"), std::string("no-cache"));
	LAPILLI_CHECK_EQ(site.answer(get("/favicon.svg"), policy).status, 200);
	for (const std::string& path : {version + "/README.md", version + "/static/favicon.svg", version + "/js/none.js", std::string("/assets/js/screen.js"), std::string("/README.md"), std::string("/assets/")})
		LAPILLI_CHECK_EQ(site.answer(get(path), policy).status, 404);
	const std::array changed{screens::File{"js/screen.js", "other"}, files[1], files[2], files[3]};
	LAPILLI_CHECK(!screens::Site{changed}.answer(get("/login"), policy).body.contains(version));
}

LAPILLI_TEST("Outer pages: who may embed them, which button comes first, and addresses that are gone") {
	const screens::Site site{files};
	int asked = 0;
	const auto policy = [&asked] {
		++asked;
		return std::string("frame-ancestors 'self' https://service.example.test");
	};
	for (const std::string path : {"/login", "/composite/login", "/start", "/recover", "/recover/qr", "/device-register", "/onboarding", "/access", "/consent", "/oidc/consent"}) {
		const auto answer = site.answer(get(path), policy);
		LAPILLI_CHECK_EQ(answer.status, 200);
		LAPILLI_CHECK(header(answer, "Content-Security-Policy").starts_with("frame-ancestors 'self' https://service.example.test; default-src 'self'"));
		LAPILLI_CHECK_EQ(header(answer, "Cache-Control"), std::string("no-store"));
	}
	const int before = asked;
	for (const std::string path : {"/", "/devices", "/admin/services", "/settings/concordia-approval"})
		LAPILLI_CHECK(header(site.answer(get(path), policy), "Content-Security-Policy").starts_with("frame-ancestors 'none'"));
	LAPILLI_CHECK_EQ(asked, before);
	LAPILLI_CHECK(site.answer(get("/login"), policy).body.contains("<div data-returning hidden>"));
	LAPILLI_CHECK(site.answer(get("/login", "a=1; cernere_passkey_registered=1"), policy).body.contains("<div data-first hidden>"));
	const auto moved = site.answer(get("/security"), policy);
	LAPILLI_CHECK(moved.status == 302 && header(moved, "Location") == "/devices");
	const auto gone = site.answer(get("/checkin"), policy);
	LAPILLI_CHECK(gone.status == 404 && gone.body.contains("この画面はありません") && !gone.body.contains("<script"));
}

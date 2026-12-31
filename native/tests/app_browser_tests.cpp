// Domain: web-frontend
#include "app/browser.hpp"
#include "lapilli/test/check.hpp"

using cr::app::Json;
using namespace cr::app::front;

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

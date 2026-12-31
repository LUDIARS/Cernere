// Domain: web-frontend
#include "app/browser.hpp"
#include "lapilli/test/check.hpp"

using namespace cr::app::front;
LAPILLI_TEST("Public HTTP routing: private health and unrelated endpoints never reach auth") {
    for (auto p : {"/api/auth/me","/api/auth/composite/allowed-origins","/auth","/ws/project",
                   "/.well-known/cernere-public-key","/oidc/token","/oidc/mcp/refresh/challenge"})
        LAPILLI_CHECK(public_api(p));
    for (auto p : {"/","/health","/api/health","/apis","/authz","/ws/projectx","/oidc/admin","/oidc/token/extra"})
        LAPILLI_CHECK(!public_api(p));
    LAPILLI_CHECK(browser_target("/login?redirect=%3F"));
    for (auto p : {"*","//other/","/x/../y","/x/%2e/y","/x%00","/a%2Fb","/a%5cb","/a\\b","/a#b","http://other/"})
        LAPILLI_CHECK(!browser_target(p));
    LAPILLI_CHECK(!browser_target("/"+std::string(4096,'a')));
}
LAPILLI_TEST("Embedding grant: empty is self, malformed fails closed, valid origins deduplicated") {
    LAPILLI_CHECK_EQ(embedding_policy(Json::array()),std::string("frame-ancestors 'self'; object-src 'none'; base-uri 'self'"));
    LAPILLI_CHECK_EQ(embedding_policy(Json::array({"https://a.invalid","https://a.invalid"})),
                     std::string("frame-ancestors 'self' https://a.invalid; object-src 'none'; base-uri 'self'"));
    LAPILLI_CHECK_THROWS_AS(embedding_policy(Json::object()),std::runtime_error);
    for (auto invalid : {"*","https://a.invalid/","https://user@a.invalid","https://a.invalid;","https://a.invalid\r\n","data:text/plain,test"})
        LAPILLI_CHECK_THROWS_AS(embedding_policy(Json::array({invalid})),std::runtime_error);
}

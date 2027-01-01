// Domain: service-connect
// つなげる名前の決まりと、戻すアドレス。
#include "app/action_policy.hpp"
#include "app/service_connect.hpp"
#include "lapilli/test/check.hpp"

using namespace cr::app;

LAPILLI_TEST("connect: the default domain is the parent of Cernere's own host, never a shared suffix") {
	LAPILLI_CHECK_EQ(connect::default_domain("https://id.example.com"), std::string("example.com"));
	LAPILLI_CHECK_EQ(connect::default_domain("https://id.auth.example.com/"), std::string("auth.example.com"));
	LAPILLI_CHECK_EQ(connect::default_domain("https://id.example.co.jp"), std::string("example.co.jp"));
	for (const auto* none : {"https://example.com", "https://example.co.jp", "https://example.com.au", "http://id.example.com", "http://localhost:5173", "https://192.0.2.10", "https://[::1]", "", "id.example.com"}) {
		LAPILLI_CHECK_EQ(connect::default_domain(none), std::string());
	}
}

LAPILLI_TEST("connect: only lowercase names under the domain, and never Cernere itself") {
	Config config;
	config.frontend_url = "https://id.example.com";
	config.public_url = "https://api.example.com";
	LAPILLI_CHECK(!connect::is_connectable(config, "cc.example.com")); // 親ドメインが空なら使えない
	config.connect_domain = "example.com";
	for (const auto* good : {"cc.example.com", "cc-nexus.example.com", "a.b.example.com"}) LAPILLI_CHECK(connect::is_connectable(config, good));
	for (const auto* bad : {"example.com", "id.example.com", "api.example.com", "cc.example.net", "ccexample.com", "cc.example.com.evil.net", "CC.example.com", "cc.example.com:8443", "cc.example.com/x", "https://cc.example.com",
	                        "user@cc.example.com", ".example.com", "-cc.example.com", "cc-.example.com", "c c.example.com", "cc..example.com", "cc.example.com.", "127.0.0.1", ""}) {
		LAPILLI_CHECK(!connect::is_connectable(config, bad));
	}
	LAPILLI_CHECK(!connect::is_connectable(config, std::string(64, 'a') + ".example.com"));
}

LAPILLI_TEST("connect: one key per host, and the way back is built from the host alone") {
	const auto* kind = connect::find_kind("concordia");
	LAPILLI_CHECK(kind != nullptr && connect::find_kind("other") == nullptr);
	const auto key = connect::project_key(*kind, "cc.example.com");
	LAPILLI_CHECK(key.starts_with("concordia-") && key.size() == 20 && key == connect::project_key(*kind, "cc.example.com") && key != connect::project_key(*kind, "cd.example.com"));
	LAPILLI_CHECK_EQ(connect::return_url("cc.example.com", "code=a&state=b"), std::string("https://cc.example.com/auth/cernere/callback?code=a&state=b"));
}

LAPILLI_TEST("connect: taking over an existing registration needs the passkey again, the first connection does not") {
	const Json payload{{"host", "cc.example.com"}};
	const auto relink = ws_proof_target("u", "service_connect", "relink", payload);
	LAPILLI_CHECK(relink && relink->action == "service_connect.relink" && relink->resource == "cc.example.com");
	for (const auto* free : {"describe", "link", "login"}) LAPILLI_CHECK(!ws_proof_target("u", "service_connect", free, payload));
}

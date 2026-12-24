// Domain: authentication
// app/auth_code の外部に繋がない部分: PKCE S256 (lib/crypto/pkce.ts) と Composite の origin の規則
// (project/composite-origin-policy.ts)。期待値は Node 22 で同じ入力を評価した結果。

#include "app/auth_code.hpp"
#include "lapilli/test/check.hpp"

#include <string>
#include <tuple>
#include <vector>

using cr::app::Json;

LAPILLI_TEST("PKCE S256: verifier shape, canonical challenge, match") {
	const std::string v = "verifier-0123456789-0123456789-0123456789-abc";
	const std::string c = "uE2T3AGHOnS-NjpxOKWgYVLWgRsEsgk2csQmWWiPzr8";
	LAPILLI_CHECK(cr::app::verify_pkce_s256(v, c));
	LAPILLI_CHECK(!cr::app::verify_pkce_s256(v + "x", c));
	LAPILLI_CHECK(!cr::app::verify_pkce_s256("short", c));
	LAPILLI_CHECK(!cr::app::verify_pkce_s256(std::string(129, 'a'), c));
	LAPILLI_CHECK(!cr::app::verify_pkce_s256(v + "!", c));
	LAPILLI_CHECK(cr::app::is_pkce_s256_challenge(Json(c)));
	LAPILLI_CHECK(!cr::app::is_pkce_s256_challenge(Json(7)));
	// 末尾の文字が正準でない (base64url に戻すと別の文字列)。
	LAPILLI_CHECK(!cr::app::is_pkce_s256_challenge(std::string_view("E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cN")));
	LAPILLI_CHECK(cr::app::is_pkce_s256_challenge(std::string_view("E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM")));
}

LAPILLI_TEST("isCompositeOrigin matches Node for production and the cernere-test development exception") {
	const std::vector<std::tuple<Json, bool, bool>> cases = {
	    {"https://a.example", true, true},     {"https://a.example/", false, false}, {"https://A.example", false, false},
	    {"http://a.example", false, true},     {"https://localhost", false, true},   {"https://x.localhost", false, true},
	    {"https://127.0.0.1", false, true},    {"https://[::1]", false, true},       {"https://u@a.example", false, false},
	    {"https://a.example:8443", true, true}, {"https://*.example", false, false}, {7, false, false},
	    {"https://a.example:443", false, false},
	};
	for (const auto& [value, prod, dev] : cases) {
		LAPILLI_CHECK_EQ(cr::app::is_composite_origin(value, "p", false), prod);
		LAPILLI_CHECK_EQ(cr::app::is_composite_origin(value, "cernere-test", true), dev);
	}
}

LAPILLI_TEST("isOriginAllowed and declaredCompositeOrigins") {
	const std::vector<std::string> allowed = {"https://a.example"};
	LAPILLI_CHECK(cr::app::is_origin_allowed("https://a.example/path?q", allowed));
	LAPILLI_CHECK(!cr::app::is_origin_allowed("https://u:p@a.example/", allowed));
	LAPILLI_CHECK(!cr::app::is_origin_allowed("https://a.example:444/", allowed));
	LAPILLI_CHECK(!cr::app::is_origin_allowed("javascript:alert(1)", allowed));
	LAPILLI_CHECK(!cr::app::is_origin_allowed("", allowed));
	const Json ok = Json{{"composite_origins", {"https://a.example", "https://a.example", "https://b.example"}}};
	LAPILLI_CHECK((cr::app::declared_composite_origins(ok, "p", false) == std::vector<std::string>{"https://a.example", "https://b.example"}));
	// 1 つでも形が違えば全部を捨てる。
	const Json bad = Json{{"composite_origins", {"https://a.example", "http://b.example"}}};
	LAPILLI_CHECK(cr::app::declared_composite_origins(bad, "p", false).empty());
	LAPILLI_CHECK(cr::app::declared_composite_origins(Json(nullptr), "p", false).empty());
}

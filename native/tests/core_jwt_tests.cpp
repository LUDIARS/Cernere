// Domain: authentication
// core/jwt: HS256 の発行・検証と、用途ごとの形の検査 (auth/jwt.ts)。
// golden は Node 22 + jsonwebtoken 9 で作ったトークン (iat を固定) と一致すること。

#include "core/jwt.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/test/check.hpp"

using cr::core::jwt::Json;
using cr::core::jwt::JwtError;
using cr::core::jwt::JwtErrorKind;
namespace jwt = cr::core::jwt;

namespace {

const std::string secret = "test-secret-for-golden";
constexpr std::int64_t now = 1'800'000'000;
// node: jwt.sign({sub, role, authEpoch:0, mfaRevision:0, tokenType:"user_access", iat: now}, secret, {expiresIn: 900})
const std::string node_token =
    "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9."
    "eyJzdWIiOiIxMTExMTExMS0yMjIyLTQzMzMtODQ0NC01NTU1NTU1NTU1NTUiLCJyb2xlIjoiZ2VuZXJhbCIsImF1dGhFcG9jaCI6MCwibWZhUmV2aXNpb24iOjAsInRva2VuVHlwZSI6InVzZXJfYWNjZXNzIiwiaWF0IjoxODAwMDAwMDAwLCJleHAiOjE4MDAwMDA5MDB9."
    "1RST3xJ1LgxvxUS1EYAZUFlGjxR1j5i_Q2DpVrz0Y_c";

Json user_claims() {
	Json c = Json::object();
	c["sub"] = "11111111-2222-4333-8444-555555555555";
	c["role"] = "general";
	c["authEpoch"] = 0;
	c["mfaRevision"] = 0;
	c["tokenType"] = "user_access";
	return c;
}

JwtErrorKind kind_of(const std::function<void()>& fn) {
	try {
		fn();
	} catch (const JwtError& e) {
		return e.kind();
	}
	throw lapilli::test::Failure("expected JwtError");
}

// 署名し直したトークン (payload を差し替える)。
std::string resign(const std::string& header_json, const std::string& payload_json, const std::string& key) {
	std::string input = lapilli::crypto::base64url_encode(header_json) + "." + lapilli::crypto::base64url_encode(payload_json);
	return input + "." + lapilli::crypto::base64url_encode(lapilli::crypto::hmac_sha256(key, input));
}

} // namespace

LAPILLI_TEST("sign matches jsonwebtoken byte for byte") {
	LAPILLI_CHECK_EQ(jwt::sign_hs256(user_claims(), secret, now, 900), node_token);
}

LAPILLI_TEST("verify accepts the Node token and returns the claims") {
	const Json claims = jwt::verify_hs256(node_token, secret, now + 10);
	LAPILLI_CHECK_EQ(claims["sub"].get<std::string>(), std::string("11111111-2222-4333-8444-555555555555"));
	LAPILLI_CHECK_EQ(claims["exp"].get<std::int64_t>(), now + 900);
	jwt::check_user_access_claims(claims);
}

LAPILLI_TEST("expiry: exp == now is expired (jsonwebtoken: clockTimestamp >= exp)") {
	LAPILLI_CHECK(kind_of([] { jwt::verify_hs256(node_token, secret, now + 900); }) == JwtErrorKind::expired);
	jwt::verify_hs256(node_token, secret, now + 899);
}

LAPILLI_TEST("wrong secret and tampered payload are rejected") {
	LAPILLI_CHECK(kind_of([] { jwt::verify_hs256(node_token, "other", now); }) == JwtErrorKind::signature);
	std::string tampered = node_token;
	tampered[60] = tampered[60] == 'A' ? 'B' : 'A';
	const auto k = kind_of([&] { jwt::verify_hs256(tampered, secret, now); });
	LAPILLI_CHECK(k == JwtErrorKind::signature || k == JwtErrorKind::malformed);
}

LAPILLI_TEST("alg none and other algorithms are rejected before the signature") {
	const std::string none = resign(R"({"alg":"none","typ":"JWT"})", R"({"sub":"x","tokenType":"user_access"})", secret);
	LAPILLI_CHECK(kind_of([&] { jwt::verify_hs256(none, secret, now); }) == JwtErrorKind::algorithm);
	const std::string rs = resign(R"({"alg":"RS256"})", R"({"sub":"x"})", secret);
	LAPILLI_CHECK(kind_of([&] { jwt::verify_hs256(rs, secret, now); }) == JwtErrorKind::algorithm);
}

LAPILLI_TEST("malformed tokens") {
	for (const std::string& bad : std::vector<std::string>{"", "a.b", "a.b.c.d", "!!!.e30.sig", std::string(jwt::max_token_bytes + 1, 'a')}) {
		LAPILLI_CHECK(kind_of([&] { jwt::verify_hs256(bad, secret, now); }) == JwtErrorKind::malformed);
	}
}

LAPILLI_TEST("nbf in the future is rejected") {
	const std::string t = resign(R"({"alg":"HS256","typ":"JWT"})", R"({"sub":"x","nbf":1800000100})", secret);
	LAPILLI_CHECK(kind_of([&] { jwt::verify_hs256(t, secret, now); }) == JwtErrorKind::not_before);
	jwt::verify_hs256(t, secret, now + 100);
}

LAPILLI_TEST("typed claims: purpose, sub, integer iat/exp with exp > iat") {
	Json c = user_claims();
	c["iat"] = now;
	c["exp"] = now + 900;
	jwt::check_typed_claims(c, "user_access");
	LAPILLI_CHECK(kind_of([&] { jwt::check_typed_claims(c, "tool"); }) == JwtErrorKind::claims);
	Json blank = c;
	blank["sub"] = "   ";
	LAPILLI_CHECK(kind_of([&] { jwt::check_typed_claims(blank, "user_access"); }) == JwtErrorKind::claims);
	Json frac = c;
	frac["iat"] = 1.5;
	LAPILLI_CHECK(kind_of([&] { jwt::check_typed_claims(frac, "user_access"); }) == JwtErrorKind::claims);
	Json whole = c;
	whole["iat"] = static_cast<double>(now); // JSON の 1800000000.0 は JS では整数
	jwt::check_typed_claims(whole, "user_access");
	Json order = c;
	order["exp"] = now;
	LAPILLI_CHECK(kind_of([&] { jwt::check_typed_claims(order, "user_access"); }) == JwtErrorKind::claims);
}

LAPILLI_TEST("user access claims: role, foreign fields, revisions, device, evidence") {
	Json c = user_claims();
	c["iat"] = now;
	c["exp"] = now + 900;
	jwt::check_user_access_claims(c);
	for (const char* foreign : {"owner", "scopes", "projectKey"}) {
		Json x = c;
		x[foreign] = "v";
		LAPILLI_CHECK(kind_of([&] { jwt::check_user_access_claims(x); }) == JwtErrorKind::claims);
	}
	Json neg = c;
	neg["authEpoch"] = -1;
	LAPILLI_CHECK(kind_of([&] { jwt::check_user_access_claims(neg); }) == JwtErrorKind::claims);
	Json unsafe = c;
	unsafe["mfaRevision"] = 9007199254740993.0;
	LAPILLI_CHECK(kind_of([&] { jwt::check_user_access_claims(unsafe); }) == JwtErrorKind::claims);
	Json device = c;
	device["deviceId"] = 5;
	LAPILLI_CHECK(kind_of([&] { jwt::check_user_access_claims(device); }) == JwtErrorKind::claims);
	Json ev = c;
	ev["authentication"] = Json{{"authTime", 1}, {"authTimeMs", 1000}, {"amr", Json::array({"pwd"})}, {"revision", 0}};
	jwt::check_user_access_claims(ev);
	ev["authentication"]["amr"] = Json::array({"sms"});
	LAPILLI_CHECK(kind_of([&] { jwt::check_user_access_claims(ev); }) == JwtErrorKind::claims);
	ev["authentication"] = Json{{"authTime", 1}, {"authTimeMs", 1000}, {"amr", Json::array({"pwd"})}, {"revision", 0}, {"x", 1}};
	LAPILLI_CHECK(kind_of([&] { jwt::check_user_access_claims(ev); }) == JwtErrorKind::claims);
	Json null_ev = c;
	null_ev["authentication"] = nullptr;
	jwt::check_user_access_claims(null_ev);
}

LAPILLI_TEST("tool and project claims") {
	Json tool = Json{{"sub", "client"}, {"owner", "u"}, {"scopes", Json::array({"a"})}, {"tokenType", "tool"}, {"iat", now}, {"exp", now + 3600}};
	jwt::check_tool_claims(tool);
	Json bad_scopes = tool;
	bad_scopes["scopes"] = Json::array({1});
	LAPILLI_CHECK(kind_of([&] { jwt::check_tool_claims(bad_scopes); }) == JwtErrorKind::claims);
	Json with_role = tool;
	with_role["role"] = "admin";
	LAPILLI_CHECK(kind_of([&] { jwt::check_tool_claims(with_role); }) == JwtErrorKind::claims);
	jwt::check_project_claims(Json{{"tokenType", "project"}});
	LAPILLI_CHECK(kind_of([] { jwt::check_project_claims(Json{{"tokenType", "user_access"}}); }) == JwtErrorKind::claims);
}

LAPILLI_TEST("extract bearer") {
	LAPILLI_CHECK(jwt::extract_bearer("Bearer abc") == std::optional<std::string>("abc"));
	LAPILLI_CHECK(!jwt::extract_bearer("bearer abc"));
	LAPILLI_CHECK(!jwt::extract_bearer("Basic abc"));
}

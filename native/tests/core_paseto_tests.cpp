// Domain: authentication
// core/paseto: v4.public の署名・検証と主張の検査 (auth/paseto.ts が使う npm `paseto` 3.x)。
// golden は Node 22 + paseto 3.1 で作ったトークン (seed = 0x01..0x20、kid = "v1"、iat: false)。
// Ed25519 は決定的なので 1 バイトも違わない。

#include "core/paseto.hpp"
#include "core/paseto_keys.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/test/check.hpp"

#include <functional>
#include <map>

using cr::core::paseto::ConsumeOptions;
using cr::core::paseto::Json;
using cr::core::paseto::PasetoError;
using cr::core::paseto::PasetoErrorKind;
namespace paseto = cr::core::paseto;

namespace {

std::string seed() {
	std::string s;
	for (int i = 1; i <= 32; ++i) s.push_back(static_cast<char>(i));
	return s;
}

std::string hex(std::string_view bytes) {
	static const char* digits = "0123456789abcdef";
	std::string out;
	for (unsigned char c : bytes) {
		out.push_back(digits[c >> 4]);
		out.push_back(digits[c & 15]);
	}
	return out;
}

const std::string node_pub_hex = "79b5562e8fe654f94078b112e8a98ba7901f853ae695bed7e0e3910bad049664";

const std::string node_token =
    "v4.public.eyJzdWIiOiJhYWFhYWFhYS0wMDAwLTQwMDAtODAwMC0wMDAwMDAwMDAwMDEiLCJwcm9qZWN0S2V5IjoibWVtb3JpYSIsInJvbGUiOiJnZW5lcmFsIiwiZGlzcGxheU5hbWUiOiJBbGljZSDml6XmnKwiLCJraW5kIjoidXNlcl9mb3JfcHJvamVjdCIsImF1ZCI6Imh0dHBzOi8vaHViLmV4YW1wbGUuY29tIiwiaWF0IjoiMjAyNy0wMS0xNVQwODowMDowMC4wMDBaIiwiZXhwIjoiMjAyNy0wMS0xNVQwODoxNTowMC4wMDBaIiwianRpIjoiMTExMTExMTEtMjIyMi00MzMzLTg0NDQtNTU1NTU1NTU1NTU1Iiwia2lkIjoidjEifTC26ds2Hfy2DoUaqZNmJGWy782RMJ7gO6Klpi-LJDPkl6jirxDfg-y504qpYZ-t3U0PcJpLtBfbS3l4BQvf-gU";

const std::string node_token_footer =
    "v4.public.eyJhIjoxfQBk9CWqV5WMvBFOOLcRvEipdNBG-8yoSU7PqctsnKKvfHYx-T4SiSBELEl1IUauBtqLH1k0Xk4ScYoivpRUzgg.a2lkLWZvb3Rlcg";

// 2027-01-15T08:00:00.000Z
constexpr std::int64_t t0 = 1'800'000'000'000;

Json claims() {
	Json c = Json::object();
	c["sub"] = "aaaaaaaa-0000-4000-8000-000000000001";
	c["projectKey"] = "memoria";
	c["role"] = "general";
	c["displayName"] = "Alice 日本";
	c["kind"] = "user_for_project";
	c["aud"] = "https://hub.example.com";
	c["iat"] = "2027-01-15T08:00:00.000Z";
	c["exp"] = "2027-01-15T08:15:00.000Z";
	c["jti"] = "11111111-2222-4333-8444-555555555555";
	return c;
}

std::string pub() { return paseto::ed25519_public_from_seed(seed()); }

ConsumeOptions opts(std::int64_t now_ms) {
	ConsumeOptions o;
	o.now_ms = now_ms;
	return o;
}

ConsumeOptions at(std::int64_t now_ms) {
	ConsumeOptions o;
	o.now_ms = now_ms;
	o.audience = "https://hub.example.com";
	return o;
}

PasetoError error_of(const std::function<void()>& fn) {
	try {
		fn();
	} catch (const PasetoError& e) {
		return e;
	}
	throw lapilli::test::Failure("expected PasetoError");
}

std::string swap_last_char(std::string token) {
	token.back() = token.back() == 'A' ? 'B' : 'A';
	return token;
}

} // namespace

LAPILLI_TEST("public key from seed matches Node") {
	LAPILLI_CHECK_EQ(hex(pub()), node_pub_hex);
	LAPILLI_CHECK(error_of([] { paseto::ed25519_public_from_seed("short"); }).kind() == PasetoErrorKind::key);
}

LAPILLI_TEST("pae matches the spec examples") {
	LAPILLI_CHECK_EQ(hex(paseto::pae({})), std::string("0000000000000000"));
	LAPILLI_CHECK_EQ(hex(paseto::pae({""})), std::string("01000000000000000000000000000000"));
	LAPILLI_CHECK_EQ(hex(paseto::pae({"test"})), std::string("0100000000000000040000000000000074657374"));
}

LAPILLI_TEST("sign_claims matches paseto V4.sign byte for byte") {
	LAPILLI_CHECK_EQ(paseto::sign_claims(claims(), seed(), std::string("v1")), node_token);
}

LAPILLI_TEST("kid replaces an existing kid and goes last") {
	Json c = claims();
	c["kid"] = "old";
	LAPILLI_CHECK_EQ(paseto::sign_claims(c, seed(), std::string("v1")), node_token);
}

LAPILLI_TEST("footer and implicit assertion match Node") {
	LAPILLI_CHECK_EQ(paseto::sign_v4_public("{\"a\":1}", seed(), "kid-footer", "impl"), node_token_footer);
	const auto v = paseto::verify_v4_public(node_token_footer, pub(), "impl");
	LAPILLI_CHECK_EQ(v.message, std::string("{\"a\":1}"));
	LAPILLI_CHECK_EQ(v.footer, std::string("kid-footer"));
	LAPILLI_CHECK(error_of([] { paseto::verify_v4_public(node_token_footer, pub(), "other"); }).kind() ==
	              PasetoErrorKind::verification_failed);
	LAPILLI_CHECK(error_of([] { paseto::verify_v4_public(node_token_footer, pub()); }).kind() ==
	              PasetoErrorKind::verification_failed);
}

LAPILLI_TEST("verify_claims accepts the Node token") {
	const Json p = paseto::verify_claims(node_token, pub(), at(t0 + 5 * 60'000));
	LAPILLI_CHECK_EQ(p["kid"].get<std::string>(), std::string("v1"));
	LAPILLI_CHECK_EQ(p["displayName"].get<std::string>(), std::string("Alice 日本"));
	LAPILLI_CHECK_EQ(paseto::verify_v4_public(node_token, pub()).footer, std::string());
}

LAPILLI_TEST("claim errors match paseto messages") {
	auto e = error_of([] { paseto::verify_claims(node_token, pub(), at(t0 + 15 * 60'000)); });
	LAPILLI_CHECK(e.kind() == PasetoErrorKind::claim_invalid);
	LAPILLI_CHECK_EQ(std::string(e.what()), std::string("token is expired"));

	e = error_of([] { paseto::verify_claims(node_token, pub(), at(t0 - 1)); });
	LAPILLI_CHECK_EQ(std::string(e.what()), std::string("token issued in the future"));

	e = error_of([] {
		auto o = at(t0 + 1000);
		o.audience = "https://other.example.com";
		paseto::verify_claims(node_token, pub(), o);
	});
	LAPILLI_CHECK(e.kind() == PasetoErrorKind::claim_invalid);
	LAPILLI_CHECK_EQ(std::string(e.what()), std::string("audience mismatch"));

	// 許容誤差の内側なら通る。
	auto tolerant = at(t0 + 15 * 60'000);
	tolerant.clock_tolerance_ms = 1;
	paseto::verify_claims(node_token, pub(), tolerant);
	auto ignore = at(t0 + 60 * 60'000);
	ignore.ignore_exp = true;
	paseto::verify_claims(node_token, pub(), ignore);
}

LAPILLI_TEST("nbf, maxTokenAge and date format") {
	const std::string key = seed();
	Json c = Json::object();
	c["nbf"] = "2027-01-15T08:10:00.000Z";
	const std::string t = paseto::sign_claims(c, key, std::nullopt);
	LAPILLI_CHECK_EQ(std::string(error_of([&] { paseto::verify_claims(t, pub(), opts(t0)); }).what()),
	                 std::string("token is not active yet"));
	paseto::verify_claims(t, pub(), opts(t0 + 10 * 60'000));

	Json aged = Json::object();
	aged["iat"] = "2027-01-15T08:00:00.000Z";
	const std::string ta = paseto::sign_claims(aged, key, std::nullopt);
	auto o = opts(t0 + 61'000);
	o.max_token_age_ms = 60'000;
	LAPILLI_CHECK_EQ(std::string(error_of([&] { paseto::verify_claims(ta, pub(), o); }).what()),
	                 std::string("maxTokenAge exceeded"));
	auto no_iat = opts(t0);
	no_iat.max_token_age_ms = 60'000;
	LAPILLI_CHECK(error_of([&] { paseto::verify_claims(t, pub(), no_iat); }).kind() == PasetoErrorKind::claim_invalid);

	Json bad = Json::object();
	bad["exp"] = 1800000000;
	LAPILLI_CHECK(error_of([&] { paseto::verify_claims(paseto::sign_claims(bad, key, std::nullopt), pub(), opts(t0)); })
	                  .kind() == PasetoErrorKind::claim_invalid);
	bad["exp"] = "not a date";
	LAPILLI_CHECK(error_of([&] { paseto::verify_claims(paseto::sign_claims(bad, key, std::nullopt), pub(), opts(t0)); })
	                  .kind() == PasetoErrorKind::claim_invalid);
	Json sub = Json::object();
	sub["sub"] = 5;
	auto so = opts(t0);
	LAPILLI_CHECK(error_of([&] { paseto::verify_claims(paseto::sign_claims(sub, key, std::nullopt), pub(), so); }).kind() ==
	              PasetoErrorKind::claim_invalid);
}

LAPILLI_TEST("tampered and malformed tokens are rejected") {
	LAPILLI_CHECK(error_of([] { paseto::verify_v4_public(swap_last_char(node_token), pub()); }).kind() ==
	              PasetoErrorKind::verification_failed);
	LAPILLI_CHECK(error_of([] { paseto::verify_v4_public("v4.local.abc", pub()); }).kind() == PasetoErrorKind::invalid);
	LAPILLI_CHECK(error_of([] { paseto::verify_v4_public("v4.public.", pub()); }).kind() == PasetoErrorKind::invalid);
	LAPILLI_CHECK(error_of([] { paseto::verify_v4_public("v4.public.abc", pub()); }).kind() == PasetoErrorKind::invalid);
	LAPILLI_CHECK(error_of([] { paseto::verify_v4_public(node_token + ".a.b", pub()); }).kind() == PasetoErrorKind::invalid);
	LAPILLI_CHECK(error_of([] { paseto::verify_v4_public(node_token + "=", pub()); }).kind() == PasetoErrorKind::invalid);
	LAPILLI_CHECK(error_of([] { paseto::verify_v4_public(std::string(paseto::max_token_bytes + 1, 'A'), pub()); }).kind() ==
	              PasetoErrorKind::invalid);
	// 別の鍵では通らない。
	std::string other = seed();
	other[0] = 9;
	LAPILLI_CHECK(error_of([&] { paseto::verify_v4_public(node_token, paseto::ed25519_public_from_seed(other)); }).kind() ==
	              PasetoErrorKind::verification_failed);
	// 署名は正しいが payload が object でない。
	const std::string arr = paseto::sign_v4_public("[1]", seed());
	LAPILLI_CHECK(error_of([&] { paseto::verify_claims(arr, pub(), opts(t0)); }).kind() ==
	              PasetoErrorKind::invalid);
}

namespace {

cr::core::EnvSource env_of(std::map<std::string, std::string> values) {
	return [values = std::move(values)](const std::string& key) -> std::optional<std::string> {
		const auto it = values.find(key);
		if (it == values.end()) return std::nullopt;
		return it->second;
	};
}

std::string b64(std::string_view raw) { return lapilli::crypto::base64_encode(raw); }

std::string seed2() {
	std::string s = seed();
	s[0] = 0x42;
	return s;
}

std::string load_error(std::map<std::string, std::string> values) {
	try {
		paseto::load_keys(env_of(std::move(values)));
	} catch (const std::runtime_error& e) {
		return e.what();
	}
	throw lapilli::test::Failure("expected load_keys to fail");
}

} // namespace

LAPILLI_TEST("load_keys: disabled without both keys, kid defaults to v1") {
	LAPILLI_CHECK(!paseto::load_keys(env_of({})));
	LAPILLI_CHECK(!paseto::load_keys(env_of({{"CERNERE_PASETO_SECRET_KEY", b64(seed())}})));
	const auto ks = paseto::load_keys(env_of({{"CERNERE_PASETO_SECRET_KEY", b64(seed())}, {"CERNERE_PASETO_PUBLIC_KEY", b64(pub())}}));
	LAPILLI_CHECK(ks.has_value());
	LAPILLI_CHECK_EQ(ks->kid, std::string("v1"));
	LAPILLI_CHECK_EQ(ks->verify_keys.size(), std::size_t{1});
	// 64 バイト (seed || public) も読む。
	const auto ks64 = paseto::load_keys(
	    env_of({{"CERNERE_PASETO_SECRET_KEY", b64(seed() + pub())}, {"CERNERE_PASETO_PUBLIC_KEY", b64(pub())}, {"CERNERE_PASETO_KID", "k2"}}));
	LAPILLI_CHECK_EQ(ks64->seed, seed());
	LAPILLI_CHECK_EQ(ks64->kid, std::string("k2"));
}

LAPILLI_TEST("signProjectToken claims match the Node token byte for byte") {
	const auto ks = paseto::load_keys(env_of({{"CERNERE_PASETO_SECRET_KEY", b64(seed())}, {"CERNERE_PASETO_PUBLIC_KEY", b64(pub())}}));
	paseto::ProjectTokenParams p;
	p.user_id = "aaaaaaaa-0000-4000-8000-000000000001";
	p.project_key = "memoria";
	p.role = "general";
	p.display_name = "Alice 日本";
	p.audience = "https://hub.example.com";
	const Json c = paseto::project_claims(p, t0, "11111111-2222-4333-8444-555555555555");
	LAPILLI_CHECK_EQ(paseto::sign(*ks, c), node_token);
	const Json v = paseto::verify_project_token(*ks, node_token, "https://hub.example.com", t0 + 1000);
	LAPILLI_CHECK_EQ(v["sub"].get<std::string>(), p.user_id);

	p.composite_grant_id = "g-1";
	const Json cg = paseto::project_claims(p, t0, "j");
	LAPILLI_CHECK_EQ(cg.begin().key(), std::string("compositeGrant"));
	LAPILLI_CHECK_EQ(cg["compositeGrant"]["version"].get<int>(), 1);
}

LAPILLI_TEST("rotation: previous public keys still verify, errors keep the Node prefix") {
	const std::string old_pub = paseto::ed25519_public_from_seed(seed2());
	const auto ks = paseto::load_keys(env_of({{"CERNERE_PASETO_SECRET_KEY", b64(seed())},
	                                          {"CERNERE_PASETO_PUBLIC_KEY", b64(pub())},
	                                          {"CERNERE_PASETO_KID", "v2"},
	                                          {"CERNERE_PASETO_PREVIOUS_PUBLIC_KEYS", " v1:" + b64(old_pub) + " , "}}));
	LAPILLI_CHECK_EQ(ks->verify_keys.size(), std::size_t{2});
	const Json keys = paseto::public_keys_json(ks);
	LAPILLI_CHECK_EQ(keys.dump(), std::string("[{\"kid\":\"v2\",\"alg\":\"EdDSA\",\"public_key\":\"") + b64(pub()) +
	                                  "\",\"current\":true},{\"kid\":\"v1\",\"alg\":\"EdDSA\",\"public_key\":\"" + b64(old_pub) +
	                                  "\",\"current\":false}]");
	LAPILLI_CHECK_EQ(paseto::public_keys_json(std::nullopt).dump(), std::string("[]"));

	// 旧鍵で署名した、まだ期限内のトークン。
	const std::string old_token = paseto::sign_claims(claims(), seed2(), std::string("v1"));
	LAPILLI_CHECK_EQ(paseto::verify(*ks, old_token, "https://hub.example.com", t0 + 1000)["kid"].get<std::string>(), std::string("v1"));

	// どの鍵でも通らない → 最後の誤りに接頭辞。
	const std::string foreign = paseto::sign_claims(claims(), std::string(32, '\x07'), std::nullopt);
	try {
		paseto::verify(*ks, foreign, "https://hub.example.com", t0 + 1000);
		throw lapilli::test::Failure("expected failure");
	} catch (const PasetoError& e) {
		LAPILLI_CHECK(e.kind() == PasetoErrorKind::verification_failed);
		LAPILLI_CHECK_EQ(std::string(e.what()), std::string("PASETO verification failed: invalid signature"));
	}
	// Node 版と同じく「最後に試した鍵」の誤りを返す: 期限切れの現行トークンでも、旧鍵の署名不一致が出る。
	LAPILLI_CHECK_EQ(std::string(error_of([&] { paseto::verify(*ks, node_token, "https://hub.example.com", t0 + 15 * 60'000); }).what()),
	                 std::string("PASETO verification failed: invalid signature"));
	const auto single = paseto::load_keys(env_of({{"CERNERE_PASETO_SECRET_KEY", b64(seed())}, {"CERNERE_PASETO_PUBLIC_KEY", b64(pub())}}));
	const auto expired = error_of([&] { paseto::verify(*single, node_token, "https://hub.example.com", t0 + 15 * 60'000); });
	LAPILLI_CHECK(expired.kind() == PasetoErrorKind::claim_invalid);
	LAPILLI_CHECK_EQ(std::string(expired.what()), std::string("PASETO verification failed: token is expired"));
	LAPILLI_CHECK(error_of([&] { paseto::verify(*ks, node_token, "", t0); }).kind() == PasetoErrorKind::claim_invalid);
	Json service = claims();
	service["kind"] = "service";
	const std::string st = paseto::sign(*ks, service);
	LAPILLI_CHECK_EQ(std::string(error_of([&] { paseto::verify_project_token(*ks, st, "https://hub.example.com", t0 + 1000); }).what()),
	                 std::string("PASETO verification failed: invalid token kind: service"));
}

LAPILLI_TEST("load_keys rejects malformed configuration") {
	LAPILLI_CHECK(load_error({{"CERNERE_PASETO_SECRET_KEY", b64("short")}, {"CERNERE_PASETO_PUBLIC_KEY", b64(pub())}})
	                  .find("PASETO key load failed: CERNERE_PASETO_SECRET_KEY length=5 (expected 32 or 64)") == 0);
	LAPILLI_CHECK(load_error({{"CERNERE_PASETO_SECRET_KEY", b64(seed())}, {"CERNERE_PASETO_PUBLIC_KEY", b64("x")}})
	                  .find("CERNERE_PASETO_PUBLIC_KEY length=1") != std::string::npos);
	LAPILLI_CHECK(load_error({{"CERNERE_PASETO_SECRET_KEY", b64(seed2())}, {"CERNERE_PASETO_PUBLIC_KEY", b64(pub())}})
	                  .find("does not match") != std::string::npos);
	LAPILLI_CHECK(load_error({{"CERNERE_PASETO_SECRET_KEY", "!!!"}, {"CERNERE_PASETO_PUBLIC_KEY", b64(pub())}})
	                  .find("not valid base64") != std::string::npos);
	const std::map<std::string, std::string> base{{"CERNERE_PASETO_SECRET_KEY", b64(seed())}, {"CERNERE_PASETO_PUBLIC_KEY", b64(pub())}};
	auto with_prev = [&](const std::string& prev) {
		auto m = base;
		m["CERNERE_PASETO_PREVIOUS_PUBLIC_KEYS"] = prev;
		return load_error(m);
	};
	LAPILLI_CHECK(with_prev("nokid").find("expected \"kid:base64\"") != std::string::npos);
	LAPILLI_CHECK(with_prev("v1:" + b64(pub())).find("duplicate kid \"v1\"") != std::string::npos);
	LAPILLI_CHECK(with_prev("old:" + b64("abc")).find("previous key kid=old length=3 (expected 32)") != std::string::npos);
}

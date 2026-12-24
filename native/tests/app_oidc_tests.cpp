// Domain: oidc-provider
// OIDC / MCP の、DB と Redis に触れない部分。正解は Node 版の値 (tests/oidc_samples.mjs)。

#include <concepts>
#include <memory>

#include <openssl/core_names.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/rsa.h>

#include "app/config.hpp"
#include "app/enterprise_policy.hpp"
#include "app/oidc_scopes.hpp"
#include "core/mcp_challenge.hpp"
#include "core/openssl_bytes.hpp"
#include "core/rsa.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/test/check.hpp"
#include "lapilli/text.hpp"
#include "oidc_samples.hpp"

using namespace cr;
using Json = lapilli::json::Json;
namespace oidc = app::oidc;

namespace {

const Json& samples() {
	static const Json data = lapilli::json::parse(oidc_samples);
	return data;
}

std::optional<std::string> maybe(const Json& object, const char* key) {
	return object.at(key).is_null() ? std::nullopt : std::optional(object.at(key).get<std::string>());
}

using Pkey = std::shared_ptr<EVP_PKEY>;

/** RFC 5903 §8.1 の鍵 (公開の試験値)。 */
Pkey rfc_device_key() {
	const std::string d = *lapilli::crypto::from_hex("c88f01f510d9ac3f70a292daa2316de544e9aab8afe84049c62a9c57862d1433");
	const std::string point = *lapilli::crypto::from_hex("04dad0b65394221cf9b051e1feca5787d098dfe637fc90b9ef945d0c37725811805271a0461cdb8252d61f"
	                                                     "1c456fa3e59ab1f45b33accf5f58389e0577b8990bb3");
	std::unique_ptr<OSSL_PARAM_BLD, decltype(&OSSL_PARAM_BLD_free)> build(OSSL_PARAM_BLD_new(), OSSL_PARAM_BLD_free);
	std::unique_ptr<BIGNUM, decltype(&BN_free)> scalar(BN_bin2bn(core::openssl_bytes(std::string_view(d)), 32, nullptr), BN_free);
	OSSL_PARAM_BLD_push_utf8_string(build.get(), OSSL_PKEY_PARAM_GROUP_NAME, "P-256", 0);
	OSSL_PARAM_BLD_push_BN(build.get(), OSSL_PKEY_PARAM_PRIV_KEY, scalar.get());
	OSSL_PARAM_BLD_push_octet_string(build.get(), OSSL_PKEY_PARAM_PUB_KEY, point.data(), point.size());
	std::unique_ptr<OSSL_PARAM, decltype(&OSSL_PARAM_free)> params(OSSL_PARAM_BLD_to_param(build.get()), OSSL_PARAM_free);
	std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> ctx(EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr), EVP_PKEY_CTX_free);
	EVP_PKEY* key = nullptr;
	if (EVP_PKEY_fromdata_init(ctx.get()) != 1 || EVP_PKEY_fromdata(ctx.get(), &key, EVP_PKEY_KEYPAIR, params.get()) != 1) {
		throw std::runtime_error("test key");
	}
	return {key, EVP_PKEY_free};
}

template <std::invocable Fn>
bool throws(Fn&& fn) {
	try {
		fn();
	} catch (const std::exception&) {
		return true;
	}
	return false;
}

core::EnvSource env_of(std::map<std::string, std::string> values) {
	values.emplace("DATABASE_URL", "postgres://x");
	values.emplace("JWT_SECRET", std::string(32, 'j'));
	return [values = std::move(values)](std::string_view key) -> std::optional<std::string> {
		const auto it = values.find(std::string(key));
		return it == values.end() ? std::nullopt : std::optional(it->second);
	};
}

} // namespace

LAPILLI_TEST("RS256: verifies a jsonwebtoken token, and builds the same header and payload") {
	const auto& s = samples();
	const auto parts = lapilli::text::split(s.at("token").get<std::string>(), '.');
	const std::string input = parts.at(0) + "." + parts.at(1);
	const std::string signature = *lapilli::crypto::base64url_decode(parts.at(2));
	const auto key = core::rsa::Key::public_from_jwk(s.at("jwk"));
	LAPILLI_CHECK(key.verify_sha256(input, signature));
	LAPILLI_CHECK(!key.verify_sha256(input + "x", signature));
	LAPILLI_CHECK(key.public_jwk() == s.at("jwk"));

	const auto own = core::rsa::Key::generate();
	const auto token = lapilli::text::split(core::rsa::sign_jwt(s.at("claims"), own, s.at("kid").get<std::string>(), 1'700'000'000, 3600), '.');
	LAPILLI_CHECK_EQ(token.at(0), parts.at(0));
	LAPILLI_CHECK_EQ(token.at(1), parts.at(1));
	LAPILLI_CHECK(own.verify_sha256(token.at(0) + "." + token.at(1), *lapilli::crypto::base64url_decode(token.at(2))));
	LAPILLI_CHECK(!key.verify_sha256(token.at(0) + "." + token.at(1), *lapilli::crypto::base64url_decode(token.at(2))));
}

LAPILLI_TEST("RSA keys: PEM round trip, public half only, short and malformed keys refused") {
	const auto key = core::rsa::Key::generate();
	const auto loaded = core::rsa::Key::private_from_pem(key.private_pem());
	LAPILLI_CHECK(loaded.public_jwk() == key.public_jwk());
	const auto published = core::rsa::Key::public_from_pem(key.public_pem());
	LAPILLI_CHECK(published.public_jwk() == key.public_jwk() && !published.has_private());
	LAPILLI_CHECK(core::rsa::Key::public_from_pem(key.private_pem()).public_jwk() == key.public_jwk());
	LAPILLI_CHECK(throws([&] { return published.private_pem(); }));
	LAPILLI_CHECK(throws([] { return core::rsa::Key::private_from_pem("not-a-pem"); }));
	std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> small(EVP_RSA_gen(1024), EVP_PKEY_free);
	Json jwk = key.public_jwk();
	BIGNUM* n = nullptr;
	LAPILLI_CHECK(EVP_PKEY_get_bn_param(small.get(), OSSL_PKEY_PARAM_RSA_N, &n) == 1);
	std::string raw(static_cast<std::size_t>(BN_num_bytes(n)), '\0');
	BN_bn2bin(n, core::openssl_bytes(raw));
	BN_free(n);
	jwk["n"] = lapilli::crypto::base64url_encode(raw);
	LAPILLI_CHECK(throws([&] { return core::rsa::Key::public_from_jwk(jwk); }));
}

LAPILLI_TEST("claims, scopes and discovery equal the Node server") {
	const auto& s = samples();
	const std::string issuer = s.at("issuer").get<std::string>();
	for (const auto& c : s.at("claimCases")) {
		const auto& u = c.at("user");
		const oidc::ClaimUser user{u.at("id").get<std::string>(), maybe(u, "email"), maybe(u, "displayName"), maybe(u, "login"),
		                           maybe(u, "avatarUrl"), u.at("hasVerifiedIdentity").get<bool>()};
		LAPILLI_CHECK_EQ(lapilli::json::stringify(oidc::build_claims(user, oidc::string_list(c.at("scope")), issuer)),
		                 lapilli::json::stringify(c.at("claims")));
	}
	for (const auto& c : s.at("scopeCases")) LAPILLI_CHECK(Json(oidc::parse_scope(c.at("raw").get<std::string>())) == c.at("out"));
	LAPILLI_CHECK_EQ(lapilli::json::stringify(oidc::discovery(issuer)), lapilli::json::stringify(s.at("discovery")));
}

LAPILLI_TEST("redirect query equals URL + searchParams.set") {
	for (const auto& c : samples().at("query")) {
		std::vector<std::pair<std::string, std::string>> params;
		for (const auto& [name, value] : c.at("params").items()) params.emplace_back(name, value.get<std::string>());
		LAPILLI_CHECK_EQ(oidc::append_query(c.at("base").get<std::string>(), params), c.at("url").get<std::string>());
	}
}

LAPILLI_TEST("MCP policy: redirect hosts, resources, permission keys and their intersection equal the Node server") {
	const auto& s = samples();
	const auto list = oidc::string_list(s.at("hosts"));
	const std::set<std::string> hosts(list.begin(), list.end());
	for (const auto& c : s.at("redirects")) {
		LAPILLI_CHECK_EQ(c.at("uri").get<std::string>() + (oidc::allowed_dcr_redirect(c.at("uri").get<std::string>(), hosts) ? " ok" : " no"),
		                 c.at("uri").get<std::string>() + (c.at("ok") == true ? " ok" : " no"));
	}
	LAPILLI_CHECK(!oidc::allowed_dcr_redirect("https://claude.ai/cb", {"other.test"}));
	for (const auto& c : s.at("resources")) LAPILLI_CHECK(oidc::is_mcp_resource(c.at("uri").get<std::string>()) == (c.at("ok") == true));
	for (const auto& c : s.at("permissions")) LAPILLI_CHECK(oidc::is_mcp_permission(c.at("key").get<std::string>()) == (c.at("ok") == true));
	const std::string read = "mcp:d:read", edit = "mcp:d:write", other = "mcp:e:export";
	LAPILLI_CHECK(oidc::effective_permissions({read, read, edit}, {read, edit, other}, {read, other}) == oidc::Strings{read});
	LAPILLI_CHECK(oidc::effective_permissions({edit}, {read}, {edit}).empty());
}

LAPILLI_TEST("MCP refresh challenge: opens a Node envelope, and every binding is authenticated") {
	const auto& c = samples().at("challenge");
	const auto device = rfc_device_key();
	const std::string plaintext = c.at("plaintext").get<std::string>();
	LAPILLI_CHECK_EQ(core::mcp_challenge::decrypt(c.at("envelope"), "client-id", device.get()), plaintext);

	const Json sealed = core::mcp_challenge::encrypt(plaintext, "challenge-id", "device-id", "client-id", c.at("devicePublic").get<std::string>());
	std::vector<std::string> own, node;
	for (const auto& [key, value] : sealed.items()) own.push_back(key);
	for (const auto& [key, value] : c.at("envelope").items()) node.push_back(key);
	LAPILLI_CHECK(own == node);
	LAPILLI_CHECK_EQ(core::mcp_challenge::decrypt(sealed, "client-id", device.get()), plaintext);
	const auto refused = [&](const char* key, const std::string& value, const std::string& client = "client-id") {
		Json changed = sealed;
		changed[key] = value;
		return throws([&] { return core::mcp_challenge::decrypt(changed, client, device.get()); });
	};
	LAPILLI_CHECK(refused("device_id", "other-device"));
	LAPILLI_CHECK(refused("challenge_id", "other-id"));
	LAPILLI_CHECK(refused("algorithm", "none"));
	LAPILLI_CHECK(refused("device_id", "device-id", "other-client"));
	std::string bytes = *lapilli::crypto::base64url_decode(sealed.at("ciphertext").get<std::string>());
	bytes[0] = static_cast<char>(bytes[0] ^ 1);
	LAPILLI_CHECK(refused("ciphertext", lapilli::crypto::base64url_encode(bytes)));
	const Pkey other(EVP_EC_gen("P-256"), EVP_PKEY_free);
	LAPILLI_CHECK(throws([&] { return core::mcp_challenge::decrypt(sealed, "client-id", other.get()); }));
}

LAPILLI_TEST("authentication freshness: revision, forced re-authentication and max_age (authentication-freshness.ts)") {
	const std::int64_t at = 1'700'000'000'123;
	const Json evidence{{"authTime", at / 1000}, {"authTimeMs", at}, {"amr", Json::array({"pwd"})}, {"revision", 3}};
	const auto current = [&](std::int64_t revision, std::optional<app::enterprise::Requirement> r, std::int64_t now) {
		return app::enterprise::is_authentication_current(evidence, revision, r ? &*r : nullptr, now);
	};
	LAPILLI_CHECK(current(3, {}, at));
	LAPILLI_CHECK(!current(4, {}, at));
	LAPILLI_CHECK(!current(3, {}, at - 1));
	LAPILLI_CHECK(current(3, {{at, true, {}}}, at + 5));
	LAPILLI_CHECK(!current(3, {{at + 1, true, {}}}, at + 5));
	LAPILLI_CHECK(current(3, {{at, false, 10}}, at + 9'999));
	LAPILLI_CHECK(!current(3, {{at, false, 10}}, at + 10'000));
	LAPILLI_CHECK(current(3, {{at, false, 0}}, at + 10'000));
}

LAPILLI_TEST("configuration: issuer, OIDC mode, keys as PEM or base64, previous keys and DCR hosts") {
	const auto key = core::rsa::Key::generate(), old = core::rsa::Key::generate();
	const std::string encoded_old = lapilli::crypto::base64_encode(old.public_pem());
	auto c = app::load_config(env_of({{"CERNERE_PUBLIC_URL", "https://issuer.example/"}, {"FRONTEND_URL", "https://front.example"},
	                                  {"CERNERE_OIDC_PRIVATE_KEY", key.private_pem()}, {"CERNERE_OIDC_KID", "k2"},
	                                  {"CERNERE_OIDC_PREVIOUS_PUBLIC_KEYS", "k1:" + encoded_old + ", "}}));
	LAPILLI_CHECK_EQ(c.oidc_issuer, std::string("https://issuer.example"));
	LAPILLI_CHECK(c.oidc_keys.enabled && c.oidc_keys.kid == "k2" && c.oidc_keys.signing->public_jwk() == key.public_jwk());
	LAPILLI_CHECK(c.oidc_keys.previous.size() == 1 && c.oidc_keys.previous[0].second.public_jwk() == old.public_jwk());
	LAPILLI_CHECK((c.mcp_dcr_hosts == std::set<std::string>{"claude.ai", "chatgpt.com", "localhost", "127.0.0.1", "issuer.example", "front.example"}));

	std::string folded = lapilli::crypto::base64_encode(key.private_pem());
	folded.insert(76, "\n");
	c = app::load_config(env_of({{"CERNERE_OIDC_PRIVATE_KEY", folded}, {"CERNERE_MCP_DCR_ALLOWED_HOSTS", " Other.test ,"},
	                             {"CERNERE_OIDC_ISSUER", "https://id.example"}}));
	LAPILLI_CHECK(c.oidc_keys.signing && c.oidc_keys.kid == "oidc-1" && c.oidc_issuer == "https://id.example");
	LAPILLI_CHECK((c.mcp_dcr_hosts == std::set<std::string>{"other.test"}));

	c = app::load_config(env_of({{"CERNERE_OIDC_MODE", " OFF "}, {"CERNERE_OIDC_PRIVATE_KEY", key.private_pem()}}));
	LAPILLI_CHECK(!c.oidc_keys.enabled && !c.oidc_keys.signing);
	const auto refused = [&](std::map<std::string, std::string> values) { return throws([&] { return app::load_config(env_of(values)); }); };
	LAPILLI_CHECK(refused({{"CERNERE_OIDC_MODE", "maybe"}}));
	LAPILLI_CHECK(refused({{"CERNERE_OIDC_PRIVATE_KEY", "not-a-pem"}}));
	LAPILLI_CHECK(refused({{"CERNERE_OIDC_PREVIOUS_PUBLIC_KEYS", encoded_old}}));
	LAPILLI_CHECK(refused({{"CERNERE_OIDC_PREVIOUS_PUBLIC_KEYS", "k1:" + encoded_old + ",k1:" + encoded_old}}));
}

// Domain: configuration-secrets
// core/env と app/config: config.ts / redis-db.ts の規則。

#include <cstdint>
#include <limits>
#include <map>
#include <stdexcept>

#include "app/config.hpp"
#include "session_key_sample.hpp"
#include "lapilli/crypto.hpp"
#include "core/env.hpp"
#include "core/integer.hpp"
#include "lapilli/test/check.hpp"

using namespace cr;

namespace {

core::EnvSource env_of(std::map<std::string, std::string> values) {
	return [values = std::move(values)](const std::string& key) -> std::optional<std::string> {
		const auto it = values.find(key);
		if (it == values.end()) return std::nullopt;
		return it->second;
	};
}

} // namespace

LAPILLI_TEST("env helpers") {
	const auto env = env_of({{"A", "x"}, {"EMPTY", ""}, {"B1", "1"}, {"BT", "true"}, {"BY", "yes"}, {"N", "42"}, {"BADN", "42x"}});
	LAPILLI_CHECK_EQ(core::env_string(env, "A", std::nullopt), std::string("x"));
	LAPILLI_CHECK_EQ(core::env_string(env, "EMPTY", std::string("fb")), std::string(""));
	LAPILLI_CHECK_EQ(core::env_string(env, "MISSING", std::string("fb")), std::string("fb"));
	LAPILLI_CHECK_THROWS_AS(core::env_string(env, "MISSING", std::nullopt), core::ConfigError);
	LAPILLI_CHECK(core::env_bool(env, "B1") && core::env_bool(env, "BT") && !core::env_bool(env, "BY"));
	LAPILLI_CHECK(core::env_bool(env, "EMPTY", true));
	LAPILLI_CHECK_EQ(core::env_int(env, "N", 1, 1, 65535), 42LL);
	LAPILLI_CHECK_EQ(core::env_int(env, "MISSING", 8080, 1, 65535), 8080LL);
	LAPILLI_CHECK_THROWS_AS(core::env_int(env, "BADN", 1, 1, 65535), core::ConfigError);
	LAPILLI_CHECK_THROWS_AS(core::env_int(env_of({{"P", "65536"}}), "P", 1, 1, 65535), core::ConfigError);
	LAPILLI_CHECK_THROWS_AS(core::env_int(env_of({{"P", "99999999999999999999999"}}), "P", 1, 1, 65535), core::ConfigError);
}

LAPILLI_TEST("REDIS_DB") {
	LAPILLI_CHECK(!app::read_redis_db(env_of({})));
	LAPILLI_CHECK(!app::read_redis_db(env_of({{"REDIS_DB", "  "}})));
	LAPILLI_CHECK(app::read_redis_db(env_of({{"REDIS_DB", "15"}})) == std::optional<int>(15));
	LAPILLI_CHECK_THROWS_AS(app::read_redis_db(env_of({{"REDIS_DB", "16"}})), core::ConfigError);
	LAPILLI_CHECK_THROWS_AS(app::read_redis_db(env_of({{"REDIS_DB", "-1"}})), core::ConfigError);
	LAPILLI_CHECK_THROWS_AS(app::read_redis_db(env_of({{"REDIS_DB", "1.5"}})), core::ConfigError);
}

LAPILLI_TEST("config: JWT_SECRET has no fallback") {
	LAPILLI_CHECK_THROWS_AS(app::load_config(env_of({})), core::ConfigError);
	LAPILLI_CHECK_THROWS_AS(app::load_config(env_of({{"JWT_SECRET", ""}})), core::ConfigError);
	const auto c = app::load_config(env_of({{"JWT_SECRET", "s"}}));
	LAPILLI_CHECK_EQ(c.listen_port, 8080);
	LAPILLI_CHECK(c.is_development && !c.is_production);
	LAPILLI_CHECK_EQ(c.redis_url, std::string("redis://127.0.0.1:6379"));
}

LAPILLI_TEST("config: production requires LISTEN_HOST; device sessions require keys") {
	LAPILLI_CHECK_THROWS_AS(app::load_config(env_of({{"JWT_SECRET", "s"}, {"CERNERE_ENV", "production"}})), core::ConfigError);
	const auto prod = app::load_config(env_of({{"JWT_SECRET", "s"}, {"CERNERE_ENV", "prod"}, {"LISTEN_HOST", "127.0.0.1"}}));
	LAPILLI_CHECK(prod.is_production && !prod.is_development);
	LAPILLI_CHECK_THROWS_AS(app::load_config(env_of({{"JWT_SECRET", "s"}, {"CERNERE_DEVICE_SESSIONS_ENABLED", "true"}})), core::ConfigError);
	LAPILLI_CHECK_THROWS_AS(app::load_config(env_of({{"JWT_SECRET", "s"}, {"CERNERE_TRUSTED_PROXIES", "x"}})), core::ConfigError);
	// APP_ENV が CERNERE_ENV の代わりに読まれる。
	const auto test = app::load_config(env_of({{"JWT_SECRET", "s"}, {"APP_ENV", "test"}}));
	LAPILLI_CHECK(!test.is_production && !test.is_development);
}

LAPILLI_TEST("load_config reads PASETO keys and refuses a broken key set") {
	const auto off = app::load_config(env_of({{"JWT_SECRET", "s"}}));
	LAPILLI_CHECK(!off.paseto.has_value());
	LAPILLI_CHECK(!off.concordia_bind);
	// seed = 0x01..0x20、公開鍵は core_paseto_tests の golden。
	const std::string seed_b64 = "AQIDBAUGBwgJCgsMDQ4PEBESExQVFhcYGRobHB0eHyA=";
	const std::string pub_b64 = "ebVWLo/mVPlAeLES6KmLp5AfhTrmlb7X4OORC60ElmQ=";
	const auto on = app::load_config(env_of({{"JWT_SECRET", "s"}, {"CERNERE_PASETO_SECRET_KEY", seed_b64}, {"CERNERE_PASETO_PUBLIC_KEY", pub_b64}}));
	LAPILLI_CHECK(on.paseto.has_value());
	LAPILLI_CHECK_EQ(on.paseto->kid, std::string("v1"));
	const lapilli::json::Json pin{{"site","test-site"},{"kid","v1"},{"public_key",pub_b64}};
	std::map<std::string,std::string> settings{
	    {"JWT_SECRET","s"}, {"CERNERE_PASETO_SECRET_KEY",seed_b64}, {"CERNERE_PASETO_PUBLIC_KEY",pub_b64},
	    {"FRONTEND_URL","https://signin.invalid"}, {"CERNERE_EX_SETTINGS_PIN",pin.dump()},
	    {"CERNERE_EX_SETTINGS_OWNER_ID","aaaaaaaa-0000-4000-8000-000000000001"},
	    {"CERNERE_EX_SETTINGS_ORG_ID","bbbbbbbb-0000-4000-8000-000000000002"}};
	LAPILLI_CHECK(app::load_config(env_of(settings)).concordia_bind.has_value());
	for (auto key : {"CERNERE_EX_SETTINGS_PIN","CERNERE_EX_SETTINGS_OWNER_ID","CERNERE_EX_SETTINGS_ORG_ID",
	                 "CERNERE_PASETO_SECRET_KEY","FRONTEND_URL"}) {
		auto partial = settings;
		partial.erase(key);
		LAPILLI_CHECK_THROWS_AS(app::load_config(env_of(partial)), core::ConfigError);
	}
	for (const auto &field : {"site","kid","public_key","policy"}) {
		auto bad = pin;
		bad[field] = "any/*";
		settings["CERNERE_EX_SETTINGS_PIN"] = bad.dump();
		LAPILLI_CHECK_THROWS_AS(app::load_config(env_of(settings)), core::ConfigError);
	}
	settings["CERNERE_EX_SETTINGS_PIN"] = "invalid";
	LAPILLI_CHECK_THROWS_AS(app::load_config(env_of(settings)), core::ConfigError);
	LAPILLI_CHECK_THROWS_AS(app::load_config(env_of({{"JWT_SECRET", "s"}, {"CERNERE_PASETO_SECRET_KEY", "AAAA"}, {"CERNERE_PASETO_PUBLIC_KEY", pub_b64}})),
	                        core::ConfigError);
}

LAPILLI_TEST("device session keys: require id and 32 bytes, separate verify and rotate as in Node") {
	std::map<std::string, std::string> env{{"JWT_SECRET", "s"}, {"CERNERE_DEVICE_SESSIONS_ENABLED", "true"},
	                                       {"CERNERE_AUTH_SESSION_KEY", std::string(43, 'A')}};
	LAPILLI_CHECK_THROWS_AS(app::load_config(env_of(env)), core::ConfigError);
	env["CERNERE_AUTH_SESSION_KEY_ID"] = "fixture";
	const auto config = app::load_config(env_of(env));
	LAPILLI_CHECK(config.device_keys && config.device_keys->id == "fixture");
	const auto probe = [](const auto& key) {
		return lapilli::crypto::hmac_sha256_hex(key, "cdt100000000-0000-4000-8000-000000000001fixture");
	};
	LAPILLI_CHECK(probe(config.device_keys->verify) == verify_probe);
	LAPILLI_CHECK(probe(config.device_keys->rotate) == rotate_probe);
	env["CERNERE_AUTH_SESSION_KEY"] = "YQ";
	LAPILLI_CHECK_THROWS_AS(app::load_config(env_of(env)), core::ConfigError);
}

LAPILLI_TEST("recovery key has no fallback and requires an explicit identifier and 32 bytes") {
	auto key = lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32));
	LAPILLI_CHECK(!app::load_config(env_of({{"JWT_SECRET","s"}})).recovery_key);
	LAPILLI_CHECK_THROWS_AS(app::load_config(env_of({{"JWT_SECRET","s"},{"CERNERE_RECOVERY_CODE_KEY",key}})),core::ConfigError);
	LAPILLI_CHECK_THROWS_AS(app::load_config(env_of({{"JWT_SECRET","s"},{"CERNERE_RECOVERY_CODE_KEY_ID","fixture"},
	                                                {"CERNERE_RECOVERY_CODE_KEY","short"}})),core::ConfigError);
	auto c=app::load_config(env_of({{"JWT_SECRET","s"},{"CERNERE_RECOVERY_CODE_KEY_ID","fixture"},
	                               {"CERNERE_RECOVERY_CODE_KEY",key}}));
	LAPILLI_CHECK(c.recovery_key && c.recovery_key->id=="fixture" && c.recovery_key->key.size()==32);
}

LAPILLI_TEST("integer: only a whole decimal number in range is accepted") {
	using cr::core::parse_integer;
	LAPILLI_CHECK_EQ(parse_integer<std::int64_t>("-9223372036854775808").value(), std::numeric_limits<std::int64_t>::min());
	LAPILLI_CHECK_EQ(parse_integer<int>("007").value(), 7);
	for (const char* bad : {"", " 1", "1 ", "+1", "1.0", "0x1", "2147483648"}) LAPILLI_CHECK(!parse_integer<int>(bad));
	LAPILLI_CHECK(!parse_integer<std::uint64_t>("-1"));
	bool thrown = false;
	try {
		(void)cr::core::require_integer<int>("12a");
	} catch (const std::runtime_error&) {
		thrown = true;
	}
	LAPILLI_CHECK(thrown);
}

LAPILLI_TEST("config: the version comes from Excubitor first and is never made up") {
	LAPILLI_CHECK_EQ(app::load_config(env_of({{"JWT_SECRET", "s"}})).version, std::string("unknown"));
	LAPILLI_CHECK_EQ(app::load_config(env_of({{"JWT_SECRET", "s"}, {"EXCUBITOR_SERVICE_VERSION", ""}, {"CERNERE_VERSION", "1.0.0"}})).version,
	                 std::string("1.0.0"));
	LAPILLI_CHECK_EQ(app::load_config(env_of({{"JWT_SECRET", "s"}, {"EXCUBITOR_SERVICE_VERSION", "2.0.0"}, {"CERNERE_VERSION", "1.0.0"}})).version,
	                 std::string("2.0.0"));
}

LAPILLI_TEST("config: mail and AWS settings left over from the Node version are never read") {
	const auto config = app::load_config([](const std::string& key) -> std::optional<std::string> {
		LAPILLI_CHECK(!key.starts_with("CERNERE_SMTP_") && key != "CERNERE_MAIL_FROM" && !key.starts_with("AWS_"));
		return key == "JWT_SECRET" ? std::optional<std::string>("fixture") : std::nullopt;
	});
	LAPILLI_CHECK_EQ(config.jwt_secret, std::string("fixture"));
}

LAPILLI_TEST("config: Concordia registration requires a complete canonical owner and target pin") {
	const std::string pin = R"({"issuer":"https://id.example.test","host":"cc.example.test","userId":"aaaaaaaa-0000-4000-8000-000000000001","tenantKind":"personal","tenantId":"aaaaaaaa-0000-4000-8000-000000000001"})";
	std::map<std::string, std::string> env{{"JWT_SECRET","fixture"}, {"FRONTEND_URL","https://id.example.test"},
	                                       {"CERNERE_OIDC_ISSUER","https://id.example.test"}};
	LAPILLI_CHECK(!app::load_config(env_of(env)).connect_owner);
	env["CERNERE_CONNECT_CONCORDIA_PIN"] = pin;
	const auto installed = app::load_config(env_of(env)).connect_owner;
	LAPILLI_CHECK(installed && installed->tenant == "personal" && installed->host == "cc.example.test");
	for (const auto& [find, replace] : {std::pair{"cc.example.test", "cc.other.test"}, {"id.example.test", "bad.example.test"},
	                                  {"personal", "default"}, {"000000000001", "000000000002"}}) {
		auto malformed = pin;
		malformed.replace(malformed.find(find), std::string_view(find).size(), replace);
		env["CERNERE_CONNECT_CONCORDIA_PIN"] = malformed;
		LAPILLI_CHECK_THROWS_AS(app::load_config(env_of(env)), core::ConfigError);
	}
	const std::string nil = "00000000-0000-0000-0000-000000000000";
	const std::string max = "ffffffff-ffff-ffff-ffff-ffffffffffff";
	for (const auto& id : {nil, max}) {
		auto fields = lapilli::json::parse(pin);
		fields["userId"] = id;
		fields["tenantId"] = id;
		env["CERNERE_CONNECT_CONCORDIA_PIN"] = fields.dump();
		LAPILLI_CHECK_THROWS_AS(app::load_config(env_of(env)), core::ConfigError);
	}
	env["CERNERE_CONNECT_CONCORDIA_PIN"] = pin.substr(0, pin.size() - 1) + R"(,"host":"cc.example.test"})";
	LAPILLI_CHECK_THROWS_AS(app::load_config(env_of(env)), core::ConfigError);
	LAPILLI_CHECK_THROWS_AS(app::load_project_registration_config(env_of(env)), core::ConfigError);
}

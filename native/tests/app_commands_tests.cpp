// Domain: authentication
// app/commands_self の純粋な部分: hqTestAccountDeletionEnabled、accessReviewOrigin、ILIKE のパターン。

#include <map>

#include "app/commands_self.hpp"
#include "lapilli/test/check.hpp"

namespace {

cr::core::EnvSource env_of(std::map<std::string, std::string> values) {
	return [values = std::move(values)](const std::string& key) -> std::optional<std::string> {
		const auto it = values.find(key);
		if (it == values.end()) return std::nullopt;
		return it->second;
	};
}

std::map<std::string, std::string> enabled_env() {
	return {{"CERNERE_HQ_TEST_ACCOUNT_DELETION", "true"},
	        {"LISTEN_HOST", "127.0.0.1"},
	        {"DATABASE_URL", "postgres://cernere@127.0.0.1:5432/cernere_test"}};
}

} // namespace

LAPILLI_TEST("hq test account deletion: every condition must hold") {
	using cr::app::hq_test_account_deletion_enabled;
	LAPILLI_CHECK(hq_test_account_deletion_enabled(env_of(enabled_env())));
	auto e = enabled_env();
	e["DATABASE_URL"] = "postgresql://u:p@db/cernere_test?sslmode=disable";
	LAPILLI_CHECK(hq_test_account_deletion_enabled(env_of(e)));
	for (const auto& [key, value] : std::map<std::string, std::string>{
	         {"CERNERE_HQ_TEST_ACCOUNT_DELETION", "1"},
	         {"LISTEN_HOST", "0.0.0.0"},
	         {"DATABASE_URL", "postgres://u@h/cernere"},
	         {"NODE_ENV", "production"},
	         {"APP_ENV", "prod"}}) {
		auto bad = enabled_env();
		bad[key] = value;
		LAPILLI_CHECK(!hq_test_account_deletion_enabled(env_of(bad)));
	}
	auto missing = enabled_env();
	missing.erase("DATABASE_URL");
	LAPILLI_CHECK(!hq_test_account_deletion_enabled(env_of(missing)));
	auto mysql = enabled_env();
	mysql["DATABASE_URL"] = "mysql://u@h/cernere_test";
	LAPILLI_CHECK(!hq_test_account_deletion_enabled(env_of(mysql)));
}

LAPILLI_TEST("ILIKE pattern escapes wildcards and backslash") {
	using cr::app::ilike_contains_pattern;
	LAPILLI_CHECK_EQ(ilike_contains_pattern("al"), std::string("%al%"));
	LAPILLI_CHECK_EQ(ilike_contains_pattern("a%b_c\\d"), std::string("%a\\%b\\_c\\\\d%"));
}

LAPILLI_TEST("access review origin: same table as access-review-origin.test.ts") {
	using cr::app::access_review_origin;
	using Json = lapilli::json::Json;
	LAPILLI_CHECK(access_review_origin(std::string("outside_venue")) ==
	              Json({{"registrationOrigin", "outside_venue"}, {"exception", true}, {"defaultDecision", "reject"}}));
	LAPILLI_CHECK(access_review_origin(std::string("anything"))["exception"] == true);
	LAPILLI_CHECK(access_review_origin(std::string("anything"))["defaultDecision"] == "reject");
	LAPILLI_CHECK(access_review_origin(std::string("venue")) ==
	              Json({{"registrationOrigin", "venue"}, {"exception", false}, {"defaultDecision", nullptr}}));
	LAPILLI_CHECK(access_review_origin(std::string("discord_vob"))["registrationOrigin"] == "discord_vob");
	LAPILLI_CHECK(access_review_origin(std::nullopt) ==
	              Json({{"registrationOrigin", nullptr}, {"exception", false}, {"defaultDecision", nullptr}}));
}

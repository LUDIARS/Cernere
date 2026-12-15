#include "app/consent.hpp"
#include "lapilli/test/check.hpp"

using namespace cr::app;

LAPILLI_TEST("project permissions: caps, missing decisions, purpose and subsequent opt-outs") {
	const auto def = lapilli::json::parse(R"({
		"profile_access":{"read":["email"],"write":[]},
		"user_data":{"columns":{"score":{"module":"home"},"old":{"module":"removed","_deleted":true}}},
		"consent":{"version":2,"permissions":[
			{"key":"profile.email","level":"recommended","purpose":" Notify ","visible_to":["self"]},
			{"key":"profile.role","level":"required","purpose":"Service","visible_to":["self"]},
			{"key":"user_data.module:home","level":"required","purpose":"Home","visible_to":["self"]}
		]}})");
	PermissionKeys grants{"identity.basic","user_data.module:home"};
	auto check = [&](PermissionKeys denied, PermissionKeys optouts) {
		return project_permissions(def, grants, denied, optouts);
	};
	auto p = check({}, {}).at("permissions");
	LAPILLI_CHECK(p.size() == 3 && p.at(0).at("allowed") == false);
	LAPILLI_CHECK(p.at(1).at("key") == "user_data.module:home" && p.at(2).at("purpose") == "Notify");
	p = check({"profile.email"}, {"profile.email"}).at("permissions");
	LAPILLI_CHECK(p.at(1).at("allowed") == true && p.at(2).at("state") == "denied");
	grants.insert("profile.email");
	auto result = check({}, {"user_data.module:z","user_data.module:a","profile.email"});
	LAPILLI_CHECK(result.at("optedOutModules") == Json::array({"a","z"}));
	LAPILLI_CHECK(result.at("permissions").at(2).at("allowed") == false);
	grants.erase("user_data.module:home");
	LAPILLI_CHECK(check({"user_data.module:home"}, {}).at("permissions").at(2).at("allowed") == false);
}

LAPILLI_TEST("service operation caps come only from valid administrator policies") {
	auto def = lapilli::json::parse(R"({"service_operations":[{"action":"upload.photo","risk":"important",
		"permissions":["identity.basic","service_operation.photo"],"upload":{"maximumBytes":2147483648,"timeoutSeconds":300}}]})");
	auto p = project_permissions(def, {"identity.basic","service_operation.photo"}, {}, {}).at("permissions");
	LAPILLI_CHECK(p.size() == 2 && p.at(1).at("key") == "service_operation.photo");
	def["service_operations"][0]["risk"] = "read";
	LAPILLI_CHECK(project_permissions(def, {}, {}, {}).at("permissions").size() == 1);
}

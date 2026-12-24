// Domain: authorization
#include "schema_samples.hpp"
#include "app/project_schema.hpp"
#include "app/signup_fields.hpp"
#include "signup_samples.hpp"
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

LAPILLI_TEST("service consent is mandatory even for legacy off and warn projects") {
	for (auto mode : {"off", "warn", "enforce"}) {
		LAPILLI_CHECK(consent_gate_action(mode, false, true, false) == "block");
		LAPILLI_CHECK(consent_gate_action(mode, true, true, false) == "pass");
		LAPILLI_CHECK(consent_gate_action(mode, true, false, true) == "block");
	}
	LAPILLI_CHECK(consent_gate_action("off", false, false, false) == "pass");
	LAPILLI_CHECK(consent_gate_action("warn", false, false, false) == "warn");
	LAPILLI_CHECK(consent_gate_action("enforce", false, false, false) == "block");
}

LAPILLI_TEST("declaration caps, version, reconsent and service audiences") {
	auto d =
	    lapilli::json::parse(R"({"profile_access":{"read":["bio"]},"user_data":{"columns":{"msg":{"module":"chat"}}},
	"consent":{"version":3,"permissions":[
	{"key":"profile.bio","level":"recommended","purpose":" intro ","visible_to":["public"]},
	{"key":"user_data.module:chat","level":"required","purpose":"share","visible_to":["self"]}]}})");
	auto previous = d.at("consent");
	LAPILLI_CHECK(consent_declaration_errors(d, nullptr).empty());
	auto r = consent_requirement(d, Json::array({"identity.basic"}), Json::array({"profile.bio"}),
	                             Json::array({Json{{"name", "Peer"}}}));
	LAPILLI_CHECK(r["missingRequired"] == Json::array({"user_data.module:chat"}) && r["pendingRecommended"].empty());
	LAPILLI_CHECK(r["view"]["reconsent"] == true);
	auto m = r["view"]["required"][1];
	LAPILLI_CHECK(m["isNew"] == true && m["sharedBeyondSelf"] == true &&
	              m["visibleTo"][1]["services"] == Json::array({"Peer"}));
	auto b = r["view"]["recommended"][0];
	LAPILLI_CHECK(b["decision"] == "denied" && b["privacyDependent"] == true && b["purpose"] == "intro");
	auto &ps = d["consent"]["permissions"];
	ps[0]["purpose"] = "changed";
	LAPILLI_CHECK(consent_declaration_errors(d, previous).empty());
	ps[0]["level"] = "required";
	LAPILLI_CHECK(consent_declaration_errors(d, previous).size() == 1);
	d["consent"]["version"] = 2;
	LAPILLI_CHECK(consent_declaration_errors(d, previous).size() == 1);
	d["consent"]["version"] = 4;
	ps[0]["key"] = "profile.email";
	LAPILLI_CHECK(consent_declaration_errors(d, previous).size() == 1);
	ps[0]["key"] = "identity.basic";
	ps[0]["level"] = "recommended";
	LAPILLI_CHECK(consent_declaration_errors(d, previous).size() == 1);
}

LAPILLI_TEST("GLab sign-up fields match Node views and conditional validation") {
	auto fixture = lapilli::json::parse(signup_samples);
	signup::Form form;
	form.version = 3;
	form.all = fixture.at("fields");
	form.seen = fixture.at("seen").at("columns");
	signup::evaluate(form, Json::object(), 2);
	LAPILLI_CHECK(form.missing == fixture.at("missing") && form.optional == fixture.at("optional") &&
	              form.asked == form.all);
	for (auto &r : fixture.at("records"))
		LAPILLI_CHECK(signup::validate(form.asked, r.at("input")) == r.at("output"));
	signup::evaluate(form, Json{{"name", "Ada"}, {"role_title", "Lead"}, {"member_type", "alumni"}}, 3);
	LAPILLI_CHECK(form.missing.empty() && form.asked.empty());
	signup::evaluate(form, Json{{"name", "Ada"}, {"role_title", "Lead"}, {"member_type", "student"}, {"grade", 0}}, 3);
	LAPILLI_CHECK(form.missing == Json::array({"department_name", "grade"}));
}
LAPILLI_TEST("signup declaration constraints and target origins") {
	auto d = lapilli::json::parse(signup_samples).at("definition").at("signup_fields");
	LAPILLI_CHECK(signup::declaration(d).size() == 7);
	auto rejects = [](Json def) {
		try {
			signup::declaration(def);
			return false;
		} catch (const AppError &e) {
			return e.status() == 501;
		}
	};
	auto bad = d;
	bad["fields"].push_back(d["fields"][0]);
	LAPILLI_CHECK(rejects(bad));
	bad = d;
	bad["fields"][0]["options"] = Json::array();
	LAPILLI_CHECK(rejects(bad));
	bad = d;
	bad["fields"][0]["column"] = "user_id";
	LAPILLI_CHECK(rejects(bad));
	bad = d;
	bad["fields"][1]["minimum"] = 1;
	LAPILLI_CHECK(rejects(bad));
	bad = d;
	bad["fields"][1]["label"] = " ";
	LAPILLI_CHECK(rejects(bad));
	LAPILLI_CHECK(signup::return_origin(
	                  "/composite/login?origin=https%3A%2F%2Fapp.example%3A443&redirect_uri=https://peer.example") ==
	              "https://app.example");
	LAPILLI_CHECK(signup::return_origin("/login?redirect_uri=https://peer.example/path") == "https://peer.example");
	for (auto s : {"//other.example/?redirect_uri=https://app.example", "https://example.test/",
	               "/login?origin=https://app.example", "/login?redirect_uri=ftp://app.example"})
		LAPILLI_CHECK(!signup::return_origin(s));
}
LAPILLI_TEST("input boundaries: UTF-16, boolean false, zero, null and bigint") {
	auto fields =
	    lapilli::json::parse(R"([{"column":"a","input":"textarea","maxLength":2,"value":null,"required":false},
 {"column":"b","input":"boolean","required":true,"value":null},
 {"column":"n","input":"number","columnType":"bigint","required":true,"value":null}])");
	auto ok = signup::validate(fields, Json{{"a", " 😀 "}, {"b", false}, {"n", " 0 "}, {"ignored", "other"}});
	LAPILLI_CHECK(ok.at("values") == Json({{"a", "😀"}, {"b", false}, {"n", 0}}));
	auto bad = signup::validate(fields, Json{{"a", "😀x"}, {"b", "yes"}, {"n", "9007199254740992"}});
	LAPILLI_CHECK(bad.at("errors").size() == 3);
	auto blank = signup::validate(fields, Json{{"a", "  "}, {"b", false}, {"n", "-9007199254740991"}});
	LAPILLI_CHECK(blank.at("values").at("a").is_null());
}

LAPILLI_TEST("schema: Node typed defaults and diagnostics") {
	const auto sample = lapilli::json::parse(schema_samples);
	for (auto &v : sample.at("defaults")) {
		try {
			auto sql = column_default(v.at("value").get<std::string>(), v.at("type").get<std::string>());
			LAPILLI_CHECK(sql == v.at("sql").get<std::string>());
		} catch (const AppError &e) {
			LAPILLI_CHECK(e.status() == 400 && v.at("error") == e.what());
		}
	}
}

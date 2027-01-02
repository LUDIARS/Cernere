// Domain: platform-ops
// 運用の道具を実際の Postgres / Redis で動かす。管理の口 (Excubitor) だけは決めた応答。

#include <cstdlib>
#include <fstream>

#include "app/operator_tools.hpp"
#include "app/preflight.hpp"
#include "app/service_connect.hpp"
#include "io/migrate.hpp"
#include "core/bcrypt.hpp"
#include "core/integer.hpp"
#include "lapilli/fs.hpp"
#include "live_world.hpp"
#include "steps_fixture.hpp"

using namespace cr;
using namespace cr::test;
namespace op = app::operators;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

namespace {

const std::string vault = "http://127.0.0.1:23456/api/v1/vault";

std::optional<std::string> connect_pin;
std::optional<std::string> env(const std::string& name) {
	if (name == "CERNERE_CONNECT_CONCORDIA_PIN") return connect_pin;
	if (name == "FRONTEND_URL" || name == "CERNERE_OIDC_ISSUER") return "https://id.example.test";
	if (name == "DATABASE_URL") return test::env_or_empty("CR_TEST_DATABASE_URL");
	if (name == "REDIS_URL") return test::env_or_empty("CR_TEST_REDIS_URL");
	if (name == "EXCUBITOR_PORT") return "23456";
	return std::nullopt;
}
std::string run(const std::vector<std::string>& arguments, core::Steps& steps = core::silent_steps()) {
	try {
		return op::run(arguments, env, world().network.outbound(), steps).message;
	} catch (const std::exception& e) {
		return "failed: " + op::failure_message(e);
	}
}

/** 入った値を覚える管理の口。secret_status は秘密を入れるときの応答。 */
Json stored = Json::object();
void vault_answers(int secret_status = 200) {
	auto& n = world().network;
	n.clear();
	stored = Json::object();
	n.on(vault, 200, Json{{"bindings", Json::object()}, {"projects", Json::array()}});
	n.on(vault + "/bindings/ops", 200, Json::object());
	for (const std::string name : {"OPS_CERNERE_CLIENT_ID", "OPS_CERNERE_CLIENT_SECRET"}) {
		n.on(vault + "/entries/" + name, [name, secret_status](const app::OutboundRequest& r) {
			stored[name] = lapilli::json::parse(r.body).at("value");
			return app::OutboundResponse{name.ends_with("SECRET") ? secret_status : 200, {}, "{}"};
		});
	}
}
std::vector<io::PgValue> project(const std::string& key) {
	const auto rows = world().db.query("SELECT client_id, client_secret_hash, is_active::text, name, schema_definition::text FROM managed_projects WHERE key = $1", {key});
	return rows.empty() ? std::vector<io::PgValue>{} : rows.rows[0];
}
/** 定義のファイルを書いて登録する。 */
std::string register_project(const Json& definition) {
	const auto file = std::filesystem::temp_directory_path() / ("cernere-definition-" + app::random_uuid() + ".json");
	std::ofstream(file) << lapilli::json::stringify(definition);
	const auto result = run({"register-project", "--file", lapilli::fs::to_utf8(file), "--service", "ops", "--env-prefix", "OPS"});
	std::filesystem::remove(file);
	return result;
}
Json definition(const std::string& name = "Ops") {
	return Json{{"project", Json{{"key", "ops"}, {"name", name}}},
	            {"hub_url", "https://ops.example.test"},
	            {"user_data", Json{{"columns", Json{{"grade", Json{{"type", "text"}, {"module", "profile"}}}, {"note", Json{{"type", "text"}, {"module", "core"}}}}}}}};
}

} // namespace

World& test::world() {
	static World w;
	return w;
}

LAPILLI_TEST("grant-admin は権限と利用の許可を付け、発行済みの token を無効にする") {
	auto& w = world();
	w.db.query("UPDATE users SET access_status = 'pending' WHERE id = $1", {bob});
	const auto epoch = cr::core::require_integer<int>(w.column(bob, "auth_epoch")), revision = cr::core::require_integer<int>(w.column(bob, "access_revision"));
	LAPILLI_CHECK_EQ(run({"grant-admin", bob}),
	                 "granted admin to " + bob + " (active passkeys: 0)\nwarning: admin cannot use recovery QR; register a second passkey before relying on this account");
	LAPILLI_CHECK(w.column(bob, "role") == "admin" && w.column(bob, "access_status") == "active");
	LAPILLI_CHECK(cr::core::require_integer<int>(w.column(bob, "auth_epoch")) == epoch + 1 && cr::core::require_integer<int>(w.column(bob, "access_revision")) == revision + 1 && !w.column(bob, "access_changed_at").empty());
	LAPILLI_CHECK(run({"grant-admin", bob}).starts_with(bob + " is already admin (active passkeys: 0)"));
	LAPILLI_CHECK_EQ(cr::core::require_integer<int>(w.column(bob, "auth_epoch")), epoch + 1);
	LAPILLI_CHECK_EQ(run({"grant-admin", "10000000-0000-4000-8000-000000000001"}), std::string("failed: User 10000000-0000-4000-8000-000000000001 not found"));
}

LAPILLI_TEST("register-project と rotate-project-secret は、秘密を Vault にだけ渡す") {
	vault_answers(500); // Vault に入らなければ DB も変えない
	LAPILLI_CHECK_EQ(register_project(definition()), std::string("failed: Vault credential save failed; Cernere DB was not updated"));
	LAPILLI_CHECK(project("ops").empty());
	LAPILLI_CHECK(world().db.query("SELECT to_regclass('project_data_ops')::text").rows[0][0] == std::nullopt);

	vault_answers();
	const std::string saved = "Project credentials saved to Excubitor Vault and Cernere DB";
	LAPILLI_CHECK_EQ(register_project(definition()), saved);
	auto row = project("ops");
	LAPILLI_CHECK(row.at(0) == stored.at("OPS_CERNERE_CLIENT_ID").get<std::string>());
	LAPILLI_CHECK(core::bcrypt::compare(stored.at("OPS_CERNERE_CLIENT_SECRET").get<std::string>(), *row.at(1)));
	LAPILLI_CHECK(lapilli::json::parse(*row.at(4)).at("hub_url") == "https://ops.example.test"); // 管理者所有の項目も入る
	LAPILLI_CHECK(world().db.query("SELECT applied_by FROM project_definition_history WHERE project_key = 'ops'").rows[0][0] == std::nullopt);
	LAPILLI_CHECK_EQ(register_project(definition()), std::string("failed: Project 'ops' already exists"));
	LAPILLI_CHECK(register_project(Json{{"project", Json{{"key", "x!"}, {"name", "x"}}}}).starts_with("failed: Invalid definition"));

	const auto client = row.at(0), before = row.at(1);
	vault_answers(500);
	LAPILLI_CHECK(run({"rotate-project-secret", "--project", "ops", "--service", "ops"}).starts_with("failed: Vault credential save failed"));
	LAPILLI_CHECK(project("ops").at(1) == before);
	vault_answers();
	test::RecordedSteps steps;
	LAPILLI_CHECK_EQ(run({"rotate-project-secret", "--project", "ops", "--service", "ops"}, steps), saved);
	row = project("ops");
	const auto text = lapilli::text::js_join(steps.events, "\n");
	LAPILLI_CHECK(text.starts_with("settings begin\nsettings done\ndefine begin\ndefine done {\"key\":\"ops\",\"reactivated\":false}\nsave-vault begin\nread-bindings begin"));
	LAPILLI_CHECK(text.ends_with("write-secret done\nsave-vault done\ncommit begin\ncommit done {\"clientId\":\"" + *client + "\"}"));
	LAPILLI_CHECK(text.find(stored.at("OPS_CERNERE_CLIENT_SECRET").get<std::string>()) == std::string::npos);
	LAPILLI_CHECK(row.at(0) == client && row.at(1) != before && core::bcrypt::compare(stored.at("OPS_CERNERE_CLIENT_SECRET").get<std::string>(), *row.at(1)));
	test::RecordedSteps missing;
	LAPILLI_CHECK_EQ(run({"rotate-project-secret", "--project", "none", "--service", "ops"}, missing), std::string("failed: Project not found"));
	LAPILLI_CHECK_EQ(missing.last(), std::string("define failed not-found"));

	// 無効にした project は、資格情報を変えずに有効へ戻す。
	vault_answers();
	world().db.query("UPDATE managed_projects SET is_active = false WHERE key = 'ops'");
	LAPILLI_CHECK_EQ(register_project(definition("Again")), std::string("Project reactivated; existing credentials and Vault bindings unchanged"));
	LAPILLI_CHECK(world().network.sent().empty());
	const auto again = project("ops");
	LAPILLI_CHECK(again.at(1) == row.at(1) && again.at(2) == "true" && again.at(3) == "Again");
}

LAPILLI_TEST("register-project respects the reserved Concordia target") {
	const auto key = app::connect::project_key(*app::connect::find_kind("concordia"), "cc.example.test");
	const Json reserved{{"project", {{"key", key}, {"name", "Fixture"}}}};
	const auto pin = Json{{"issuer", "https://id.example.test"}, {"host", "cc.example.test"},
	                      {"userId", admin}, {"tenantKind", "personal"}, {"tenantId", admin}}.dump();
	const auto guarded = [&](const Json& payload) {
		connect_pin = pin;
		const auto result = register_project(payload);
		connect_pin.reset();
		return result;
	};
	vault_answers();
	LAPILLI_CHECK_EQ(guarded(reserved), std::string("failed: Service connection must use the registration flow"));
	LAPILLI_CHECK(project(key).empty() && world().network.sent().empty());
	LAPILLI_CHECK_EQ(register_project(reserved), std::string("failed: Service connection must use the registration flow"));
	LAPILLI_CHECK(project(key).empty() && world().network.sent().empty());
	// Model a previously connected service whose owner-authorized reservation already exists.
	world().db.transaction([&](io::Database& tx) {
		tx.query("INSERT INTO concordia_registration_reservation(project_key,issuer,owner_id,tenant,host) "
		         "VALUES($1,'https://id.example.test',$2,'personal','cc.example.test')", {key, admin});
		tx.query("INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition,is_active) "
		         "VALUES($1,'fixture_cc','Fixture','fixture-cc','fixture-digest',"
		         "'{\"connected_host\":\"cc.example.test\",\"operator_tenant\":\"personal\"}'::jsonb,false)", {key});
	});
	const auto connected = project(key);
	LAPILLI_CHECK_EQ(guarded(reserved), std::string("failed: Service connection must use the registration flow"));
	LAPILLI_CHECK_EQ(register_project(reserved), std::string("failed: Service connection must use the registration flow"));
	LAPILLI_CHECK(project(key) == connected && world().network.sent().empty());
	connect_pin = pin;
	const auto rotated = run({"rotate-project-secret", "--project", key, "--service", "ops", "--env-prefix", "OPS"});
	connect_pin.reset();
	LAPILLI_CHECK_EQ(rotated, std::string("Project credentials saved to Excubitor Vault and Cernere DB"));
	const auto after_rotation = project(key);
	LAPILLI_CHECK(after_rotation.at(0) == connected.at(0) && after_rotation.at(1) != connected.at(1));
	LAPILLI_CHECK(after_rotation.at(2) == connected.at(2) && after_rotation.at(4) == connected.at(4));
	const Json ordinary{{"project", {{"key", "ordinary-pinned-site"}, {"name", "Fixture"}}}};
	LAPILLI_CHECK_EQ(guarded(ordinary), std::string("Project credentials saved to Excubitor Vault and Cernere DB"));
}

LAPILLI_TEST("grant-data-sharing は、相手ごとの許可だけを足すか置き換える") {
	// JSONB は項目の順を保たないので、順を見ない型で比べる。
	const auto shares_are = [](const Json& expected) {
		const auto found = lapilli::json::parse(*project("ops").at(4)).at("data_sharing");
		return nlohmann::json::parse(found.dump()) == nlohmann::json::parse(expected.dump());
	};
	const auto before = lapilli::json::parse(*project("ops").at(4));
	LAPILLI_CHECK_EQ(run({"grant-data-sharing", "--project", "ops", "--grant-to", "aedilis", "--columns", "grade", "--columns", "note", "--modules", "profile", "--description", "学年の参照"}),
	                 std::string("data_sharing updated: ops -> aedilis (read; modules: profile; columns: grade, note)"));
	LAPILLI_CHECK((shares_are(Json::array({Json{{"project_key", "aedilis"}, {"access", "read"}, {"modules", {"profile"}}, {"columns", {"grade", "note"}}, {"description", "学年の参照"}}}))));
	run({"grant-data-sharing", "--project", "ops", "--grant-to", "other", "--access", "readwrite"});
	LAPILLI_CHECK_EQ(run({"grant-data-sharing", "--project", "ops", "--grant-to", "aedilis", "--columns", "grade"}),
	                 std::string("data_sharing updated: ops -> aedilis (read; modules: all; columns: grade)"));
	LAPILLI_CHECK((shares_are(Json::array({Json{{"project_key", "other"}, {"access", "readwrite"}}, Json{{"project_key", "aedilis"}, {"access", "read"}, {"columns", {"grade"}}}}))));
	auto after = lapilli::json::parse(*project("ops").at(4));
	after.erase("data_sharing");
	LAPILLI_CHECK(after == before);
	LAPILLI_CHECK_EQ(run({"grant-data-sharing", "--project", "none", "--grant-to", "x"}), std::string("failed: project \"none\" not found"));
}

LAPILLI_TEST("register-oidc-client は秘密を 1 回だけ返す") {
	const auto out = run({"register-oidc-client", "--name", "Access", "--redirect", "https://team.example.test/callback", "--redirect", "https://b.example.test/cb", "--scopes", "openid  email"});
	const auto field = [&out](const std::string& name) {
		const auto at = out.find(name) + 17 - 2;
		return out.substr(at + 2, out.find_first_of(" \n", at + 2) - at - 2);
	};
	const auto rows = world().db.query("SELECT client_secret_hash, redirect_uris::text, scopes::text, created_by, name FROM oidc_clients WHERE client_id = $1", {field("client_id")});
	LAPILLI_CHECK(rows.size() == 1 && core::bcrypt::compare(field("client_secret"), *rows.rows[0][0]));
	LAPILLI_CHECK((lapilli::json::parse(*rows.rows[0][1]) == Json{"https://team.example.test/callback", "https://b.example.test/cb"}));
	LAPILLI_CHECK((lapilli::json::parse(*rows.rows[0][2]) == Json{"openid", "email"}) && rows.rows[0][3] == std::nullopt && rows.rows[0][4] == "Access");
	LAPILLI_CHECK(run({"register-oidc-client", "--name", "Bad", "--redirect", "http://remote.example.test/cb"}).starts_with("failed: "));
}

LAPILLI_TEST("同じ PC の口へは実際の通信で届き、ほかへは送らない") {
	const auto send = app::make_loopback_outbound();
	app::OutboundRequest request;
	request.url = "http://127.0.0.1:" + std::to_string(world().port) + "/health";
	LAPILLI_CHECK_EQ(send(request).status, 200);
	for (const std::string url : {"https://127.0.0.1/", "http://example.com/", "http://127.0.0.1.example.com/", "file:///etc/hosts"}) {
		request.url = url;
		LAPILLI_CHECK_EQ(refusal([&] {
			                 try {
				                 send(request);
			                 } catch (const std::invalid_argument& e) {
				                 throw app::AppError(400, e.what());
			                 }
		                 }),
		                 std::string("400 Only the loopback endpoint is allowed"));
	}
}

LAPILLI_TEST("起動の前の点検は、何も書かずに足りないものを並べる") {
	auto& w = world();
	const std::filesystem::path migrations = test::env_or_empty("CR_MIGRATIONS_DIR");
	app::Config config = w.config;
	std::string out;
	std::function<std::string()> link = [] { return std::string("this machine"); };
	const auto check = [&](const std::string& skip, bool redis = true) {
		out.clear();
		const core::EnvSource settings = [&skip](const std::string& name) -> std::optional<std::string> {
			if (name == "CERNERE_MIGRATIONS_SKIP") return skip;
			return std::nullopt;
		};
		return app::preflight(config, settings, w.db, [redis] { return redis; }, migrations, [&out](const std::string& line) { out += line + "\n"; }, link);
	};
	const auto count = [&](const std::string& table) { return *w.db.query("SELECT count(*)::text AS n FROM " + table).at(0, "n"); };
	const auto has = [&](const std::string& text) { return out.find(text) != std::string::npos; };
	const auto secret = core::secret_box::decode_key(std::string(32, 'k'));
	config.secret_key = secret;

	w.db.query("DELETE FROM oidc_signing_keys");
	const auto applied = count("_migrations");
	LAPILLI_CHECK(check(kFreshDbSkip) && has("ok    migrations: none pending") && has("no signing key yet"));
	LAPILLI_CHECK(count("oidc_signing_keys") == "0"); // 点検では鍵を作らない
	LAPILLI_CHECK(check("") && has("warn  migrations: 5 pending (075_"));
	LAPILLI_CHECK(!check("no-such-group") && has("error database: CERNERE_MIGRATIONS_SKIP"));
	LAPILLI_CHECK(!check(kFreshDbSkip, false) && has("error redis: not reachable") && has("check failed"));

	app::OidcKeys::load(w.db, config); // 最初の起動で作られる鍵
	LAPILLI_CHECK(check(kFreshDbSkip) && has("stored signing key is readable"));
	config.secret_key.reset();
	LAPILLI_CHECK(!check(kFreshDbSkip) && has("error oidc: stored signing key is not readable"));
	config.secret_key = secret;
	LAPILLI_CHECK(count("oidc_signing_keys") == "1" && count("_migrations") == applied);

	// サービス間の接続は、設定があるときだけ試し、開けなければ点検が通らない。
	LAPILLI_CHECK(check(kFreshDbSkip) && has("warn  service link: off (CERNERE_SERVICE_LINK_KEY)"));
	config.service_link = app::ServiceLinkConfig{.private_key_pem = "unused", .port = {}};
	LAPILLI_CHECK(check(kFreshDbSkip) && has("ok    service link: opens on this machine"));
	link = []() -> std::string { throw std::runtime_error("no folder"); };
	LAPILLI_CHECK(!check(kFreshDbSkip) && has("error service link: no folder") && has("check failed"));
	config.service_link.reset();

	// 改名の前の記録だけがある DB でも、流し直すことにはならない。
	const auto renames = io::renamed_migrations_in(migrations);
	LAPILLI_CHECK(!renames.empty());
	w.db.query("UPDATE _migrations SET version = $1 WHERE version = $2", {renames[0].first, renames[0].second});
	LAPILLI_CHECK(check(kFreshDbSkip) && has("ok    migrations: none pending"));
	w.db.query("UPDATE _migrations SET version = $2 WHERE version = $1", {renames[0].first, renames[0].second});
}

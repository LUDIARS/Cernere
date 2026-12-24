// Domain: glab-membership
// GLab の在籍と GitHub 連携を端から端まで (実際の Postgres / Redis、127.0.0.1 の C++ サーバ、GitHub だけは決めた応答)。
// server/tests/glab/glab-membership-github.test.ts の振る舞いを移した。

#include <atomic>
#include <thread>

#include "app/glab.hpp"
#include "glab_samples.hpp"
#include "live_world.hpp"

using namespace cr;
using namespace cr::test;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

namespace {

const std::string organization = "22222222-2222-4222-8222-222222222222";
const std::string outsider = "eeeeeeee-0000-4000-8000-000000000005";
const std::string api = "https://api.github.com";
const std::string teams = api + "/orgs/glab-org/teams/";
const std::string secret(16, 'w');

const Json& data() {
	static const Json parsed = lapilli::json::parse(glab_samples);
	return parsed;
}

void prepare(World& w) {
	w.config.glab = app::GlabConfig{
	    .organization_id = organization,
	    .github = app::GlabConfig::Github{.org = "glab-org",
	                                      .app_id = "123",
	                                      .installation_id = "456",
	                                      .private_key_pem = w.key.private_pem(),
	                                      .webhook_secret = secret,
	                                      .student_team = "students",
	                                      .alumni_team = "alumni"},
	};
	w.db.query("INSERT INTO organizations (id, name, slug, created_by) VALUES ($1, 'GLab', 'glab', $2)", {organization, admin});
	w.db.query("INSERT INTO users (id, login, display_name, access_status) VALUES ($1, 'outsider', 'outsider', 'active')", {outsider});
	// alice が leader、bob は GitHub 連携済みの member。
	w.db.query("INSERT INTO organization_members (organization_id, user_id, role) VALUES ($1, $2, 'leader'), ($1, $3, 'member')", {organization, alice, bob});
	w.db.query("UPDATE users SET github_id = 7 WHERE id = $1", {bob});
	w.glab = std::make_unique<app::glab::Runtime>(w.config, w.external.fetch);
	app::glab::register_commands(*w.dispatcher, *w.glab);
}

/** GitHub が普通に答える状態。 */
void github_ok() {
	auto& n = world().network;
	n.clear();
	n.on(api + "/app/installations/456/access_tokens", 201, Json{{"token", "inst"}, {"expires_at", core::to_iso8601(core::now_ms() + 3'600'000)}});
	n.on(api + "/user/7", 200, Json{{"login", "Bob-Login"}});
	for (const std::string team : {"students", "alumni"}) {
		n.on(teams + team + "/memberships/Bob-Login", [](const app::OutboundRequest& r) { return app::OutboundResponse{r.method == "PUT" ? 200 : 204, {}, "{}"}; });
		n.on(teams + team + "/repos/glab-org/app", 204, Json());
	}
}

Json command(const std::string& actor, const std::string& action, const Json& payload = Json::object()) { return world().command(actor, "glab_membership", action, payload); }
Json change(const std::string& action) { return command(alice, action, Json{{"userId", bob}}); }
std::string refused(const std::string& actor, const std::string& action, const Json& payload = Json::object()) {
	return refusal([&] { command(actor, action, payload); });
}

/** token の発行を除いた、GitHub への "METHOD path"。 */
std::vector<std::string> calls() {
	std::vector<std::string> out;
	for (const auto& r : world().network.sent()) {
		if (!r.url.ends_with("/access_tokens")) out.push_back(r.method + " " + r.url.substr(api.size()));
	}
	return out;
}

Json member(const std::string& user) {
	const auto listed = command(alice, "list");
	for (const auto& m : listed.at("members")) {
		if (m.at("userId") == user) return m;
	}
	return nullptr;
}

Reply hook(const std::string& event, const std::string& body, const std::string& key = secret) {
	return request(http::verb::post, "/api/glab/github/webhook",
	               {{"X-GitHub-Event", event}, {"X-Hub-Signature-256", "sha256=" + lapilli::crypto::hmac_sha256_hex(key, body)}, {"Content-Type", "application/json"}}, body);
}

} // namespace

World& test::world() {
	static World w(prepare);
	return w;
}

LAPILLI_TEST("在籍を扱えるのは leader 以上と管理者だけで、自分の区分は変えられない") {
	const std::string denied = "403 GLab leader or above is required";
	const Json target{{"userId", bob}};
	for (const std::string action : {"list", "join", "sync", "reconcile", "apply_org_settings"}) {
		LAPILLI_CHECK_EQ(refused(bob, action, target), denied);
		LAPILLI_CHECK_EQ(refused(outsider, action, target), denied);
	}
	LAPILLI_CHECK_EQ(refused(alice, "join", Json{{"userId", alice}}), std::string("403 You cannot change your own GLab status"));
	LAPILLI_CHECK_EQ(refused(alice, "join", Json{{"userId", outsider}}), std::string("404 Not a member of the GLab organization"));
	LAPILLI_CHECK_EQ(refused(alice, "join", Json{{"userId", "x"}}), std::string("400 userId is required"));
	LAPILLI_CHECK_EQ(refused(alice, "join", Json{{"userId", "------------------------------------"}}), std::string("404 Not a member of the GLab organization"));
	LAPILLI_CHECK_EQ(refused(alice, "sync", target), std::string("404 No GLab membership record"));
	LAPILLI_CHECK_EQ(refused(alice, "graduate", target), std::string("409 Record the GLab join first"));
	LAPILLI_CHECK_EQ(refused(alice, "apply_org_settings"), std::string("403 System admin required"));
	LAPILLI_CHECK_EQ(refused(alice, "nope"), std::string("400 Unknown glab_membership action: nope"));
	LAPILLI_CHECK(command(admin, "list").at("members").size() == 2);
	LAPILLI_CHECK_EQ(lapilli::json::stringify(member(bob)),
	                 lapilli::json::stringify(Json{{"userId", bob}, {"displayName", "bob"}, {"orgRole", "member"}, {"githubLinked", true}, {"status", nullptr}, {"joinedAt", nullptr},
	                                               {"alumniAt", nullptr}, {"githubSyncedAt", nullptr}, {"githubSyncError", nullptr}}));
}

LAPILLI_TEST("区分の変更は記録してから、前のチームを外して次のチームに入れる") {
	github_ok();
	LAPILLI_CHECK((change("join") == Json{{"status", "student"}, {"github", Json{{"kind", "synced"}, {"login", "Bob-Login"}}}}));
	LAPILLI_CHECK((calls() == std::vector<std::string>{"GET /user/7", "DELETE /orgs/glab-org/teams/alumni/memberships/Bob-Login", "PUT /orgs/glab-org/teams/students/memberships/Bob-Login"}));
	auto row = member(bob);
	const auto joined = row.at("joinedAt");
	LAPILLI_CHECK(row.at("status") == "student" && joined.is_string() && row.at("githubSyncedAt").is_string() && row.at("githubSyncError").is_null());
	LAPILLI_CHECK_EQ(refused(alice, "join", Json{{"userId", bob}}), std::string("409 Already recorded as a GLab member"));

	// GitHub の失敗は記録を戻さず、理由を残す。前に反映した時刻は残る。
	world().network.clear();
	world().network.on(api + "/user/7", 200, Json{{"login", "Bob-Login"}});
	world().network.on(teams + "students/memberships/Bob-Login", 500, Json::object());
	LAPILLI_CHECK((change("graduate") == Json{{"status", "alumni"}, {"github", Json{{"kind", "failed"}, {"error", "GitHub team remove failed (500)"}}}}));
	row = member(bob);
	LAPILLI_CHECK(row.at("status") == "alumni" && row.at("joinedAt") == joined && row.at("alumniAt").is_string());
	LAPILLI_CHECK(row.at("githubSyncError") == "GitHub team remove failed (500)" && row.at("githubSyncedAt").is_string());
	world().network.clear(); // 届かない
	LAPILLI_CHECK((command(alice, "sync", Json{{"userId", bob}}) == Json{{"github", Json{{"kind", "failed"}, {"error", "GitHub could not be reached"}}}}));
	github_ok();
	LAPILLI_CHECK((command(alice, "sync", Json{{"userId", bob}}).at("github").at("kind") == "synced" && member(bob).at("githubSyncError").is_null()));
	LAPILLI_CHECK((calls().at(1) == "DELETE /orgs/glab-org/teams/students/memberships/Bob-Login"));
	LAPILLI_CHECK(change("restore_student").at("status") == "student" && member(bob).at("alumniAt").is_null());

	// 未連携・GitHub に居ない人は、反映しない理由を残す。
	world().network.on(api + "/user/7", 404, Json::object());
	LAPILLI_CHECK((command(alice, "sync", Json{{"userId", bob}}).at("github") == Json{{"kind", "skipped"}, {"reason", "github_user_missing"}}));
	world().db.query("UPDATE users SET github_id = NULL WHERE id = $1", {bob});
	LAPILLI_CHECK((command(alice, "sync", Json{{"userId", bob}}).at("github") == Json{{"kind", "skipped"}, {"reason", "github_unlinked"}}));
	LAPILLI_CHECK(member(bob).at("githubSyncError") == "github_unlinked" && member(bob).at("githubLinked") == false);
	world().db.query("UPDATE users SET github_id = 7 WHERE id = $1", {bob});
}

LAPILLI_TEST("同時の入会は 1 回だけ記録する") {
	github_ok();
	world().db.query("DELETE FROM glab_memberships");
	std::atomic<int> joined = 0, conflicts = 0;
	{
		std::vector<std::jthread> actors;
		for (const auto& actor : {admin, alice}) {
			actors.emplace_back([&, actor] {
				const auto result = refused(actor, "join", Json{{"userId", bob}});
				if (result == "ok") ++joined;
				if (result == "409 Already recorded as a GLab member") ++conflicts;
			});
		}
	}
	LAPILLI_CHECK(joined == 1 && conflicts == 1);

	// 先の人の変更が終わるのを待った側は、待つ前ではなく、終わった後の記録を見る。
	world().db.query("DELETE FROM glab_memberships");
	std::string waited;
	{
		std::jthread second;
		world().db.transaction([&](io::Database& tx) {
			tx.query("SELECT 1 FROM organization_members WHERE organization_id = $1 AND user_id = $2 FOR UPDATE", {organization, bob});
			second = std::jthread([&] { waited = refused(alice, "join", Json{{"userId", bob}}); });
			for (int i = 0; i < 1000 && world().db.query("SELECT 1 FROM pg_stat_activity WHERE datname = current_database() AND wait_event_type = 'Lock'").empty(); ++i)
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			tx.query("INSERT INTO glab_memberships (organization_id, user_id, status, joined_at, updated_by) VALUES ($1, $2, 'student', now(), $3)", {organization, bob, admin});
		});
	}
	LAPILLI_CHECK_EQ(waited, "409 Already recorded as a GLab member");
}

LAPILLI_TEST("照合は記録とチームの食い違いを返し、組織の設定は管理者だけが変える") {
	github_ok();
	auto& n = world().network;
	n.on(teams + "students/members?per_page=100&page=1", 200, Json::array({Json{{"login", "stranger"}}}));
	n.on(teams + "alumni/members?per_page=100&page=1", 200, Json::array({Json{{"login", "bob-login"}}}));
	n.on(teams + "students/invitations?per_page=100", 200, Json::array());
	n.on(teams + "alumni/invitations?per_page=100", 200, Json::array());
	const auto found = command(alice, "reconcile").at("discrepancies");
	std::vector<std::string> kinds;
	for (const auto& d : found) kinds.push_back(d.at("kind").get<std::string>());
	LAPILLI_CHECK((kinds == std::vector<std::string>{"student_missing", "student_in_alumni_team", "unknown_member"}));
	n.on(api + "/orgs/glab-org", 200, Json::object());
	LAPILLI_CHECK((command(admin, "apply_org_settings") == Json{{"ok", true}}));
	LAPILLI_CHECK(n.sent().back().method == "PATCH");
}

LAPILLI_TEST("webhook は署名を確かめ、在校生が作ったものにだけ権限を付けて記録する") {
	auto& w = world();
	for (const auto& sample : data().at("webhooks")) {
		github_ok();
		w.db.query("DELETE FROM glab_github_repos");
		w.db.query("DELETE FROM glab_memberships");
		if (!sample.at("status").is_null()) {
			w.db.query("INSERT INTO glab_memberships (organization_id, user_id, status, joined_at) VALUES ($1, $2, $3, now())", {organization, bob, sample.at("status").get<std::string>()});
		}
		const auto reply = hook(sample.at("event").get<std::string>(), lapilli::json::stringify(sample.at("payload")));
		LAPILLI_CHECK_EQ(reply.status, 200);
		LAPILLI_CHECK_EQ(lapilli::json::stringify(reply.body), lapilli::json::stringify(sample.at("value")));
		std::vector<std::string> expected;
		for (const auto& g : sample.at("grants")) {
			expected.push_back("PUT /orgs/glab-org/teams/" + std::string(g.at("team") == "students" ? "students" : "alumni") + "/repos/" + g.at("repo").get<std::string>());
		}
		LAPILLI_CHECK(calls() == expected);
		const auto rows = w.db.query("SELECT repo_full_name, creator_github_id::text, creator_user_id, creator_status, granted_at IS NOT NULL FROM glab_github_repos");
		const auto& recorded = sample.at("recorded");
		LAPILLI_CHECK_EQ(rows.size(), std::size_t{recorded.is_null() ? 0U : 1U});
		if (rows.empty() || recorded.is_null()) continue;
		const auto& r = rows.rows[0];
		LAPILLI_CHECK(r[0] == recorded.at("repoFullName").get<std::string>() && (r[4] == "t") == recorded.at("grantedAt").get<bool>());
		LAPILLI_CHECK(r[1].has_value() == !recorded.at("creatorGithubId").is_null() && r[2].has_value() == !recorded.at("creatorUserId").is_null());
		LAPILLI_CHECK(r[3].value_or("") == (recorded.at("creatorStatus").is_null() ? "" : recorded.at("creatorStatus").get<std::string>()));
	}
	LAPILLI_CHECK_EQ(hook("ping", "{}", "another-secret-value").status, 401);
	LAPILLI_CHECK_EQ(request(http::verb::post, "/api/glab/github/webhook", {{"X-GitHub-Event", "ping"}}, "{}").status, 401);
	LAPILLI_CHECK_EQ(hook("ping", "{").status, 400);
}

LAPILLI_TEST("設定が無ければ、記録も webhook も使えない") {
	auto& w = world();
	const auto saved = w.config.glab;
	auto client = std::move(w.glab->github);
	LAPILLI_CHECK_EQ(hook("ping", "{}").status, 503);
	LAPILLI_CHECK(command(alice, "list").at("githubConfigured") == false);
	LAPILLI_CHECK_EQ(refused(alice, "reconcile"), std::string("503 GitHub is not configured"));
	w.config.glab.reset();
	LAPILLI_CHECK_EQ(refused(admin, "list"), std::string("503 GLab membership is not configured"));
	w.config.glab = saved;
	w.glab->github = std::move(client);
}

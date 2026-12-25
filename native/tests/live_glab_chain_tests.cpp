// Domain: glab-membership
// 画面から始める在籍の操作を端から端まで (実際の Postgres / Redis、127.0.0.1 の C++ サーバ、GitHub だけは決めた応答)。
// HTTPS で始め、HTTPS と /auth の WebSocket で続きを読む形も、ここで確かめる。

#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <latch>
#include <map>
#include <memory>
#include <thread>

#include <boost/beast/websocket.hpp>

#include "app/glab_chain.hpp"
#include "live_world.hpp"

using namespace cr;
using namespace cr::test;
namespace websocket = beast::websocket;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

namespace {

const std::string organization = "22222222-2222-4222-8222-222222222222";
const std::string api = "https://api.github.com";
const std::string teams = api + "/orgs/glab-org/teams/";

void prepare(World& w) {
	w.config.glab = app::GlabConfig{
	    .organization_id = organization,
	    .github = app::GlabConfig::Github{.org = "glab-org", .app_id = "123", .installation_id = "456", .private_key_pem = w.key.private_pem(), .webhook_secret = std::string(16, 'w'),
	                                      .student_team = "students", .alumni_team = "alumni"},
	};
	w.db.query("INSERT INTO organizations (id, name, slug, created_by) VALUES ($1, 'GLab', 'glab', $2)", {organization, admin});
	w.db.query("INSERT INTO organization_members (organization_id, user_id, role) VALUES ($1, $2, 'leader'), ($1, $3, 'member')", {organization, alice, bob});
	w.db.query("UPDATE users SET github_id = 7 WHERE id = $1", {bob});
	w.glab = std::make_unique<app::glab::Runtime>(w.config, w.external.fetch);
	app::glab::register_chains(*w.chains, *w.glab);
}

using Handler = std::function<app::OutboundResponse(const app::OutboundRequest&)>;
Handler answers(int status, const Json& body = Json::object()) {
	return [status, text = lapilli::json::stringify(body)](const app::OutboundRequest&) { return app::OutboundResponse{status, {}, text}; };
}
void github_ok() {
	auto& n = world().network;
	n.clear();
	n.on(api + "/app/installations/456/access_tokens", answers(201, Json{{"token", "inst"}, {"expires_at", core::to_iso8601(core::now_ms() + 3'600'000)}}));
	n.on(api + "/user/7", answers(200, Json{{"login", "Bob-Login"}}));
	for (const std::string team : {"students", "alumni"}) {
		n.on(teams + team + "/memberships/Bob-Login", [](const app::OutboundRequest& r) { return app::OutboundResponse{r.method == "PUT" ? 200 : 204, {}, "{}"}; });
		n.on(teams + team + "/members?per_page=100&page=1", answers(200, Json::array()));
		n.on(teams + team + "/invitations?per_page=100", answers(200, Json::array()));
	}
	n.on(api + "/orgs/glab-org", answers(200));
}
void not_recorded() { world().db.query("DELETE FROM glab_memberships"); }

/** 相手の仕事が進むのを待つ。遅い機械でも、順番が入れ替わらないようにする。 */
void wait_until(const std::string& what, const std::function<bool()>& reached) {
	for (int i = 0; i < 1000; ++i) {
		if (reached()) return;
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	throw std::runtime_error("did not happen: " + what);
}

/** GitHub の答えを止めておく門。待っている側が門より長く残ってもよいように、中身は共有で持つ。 */
class Gate {
public:
	/** 止めた要求が、ここまで来るのを待つ。 */
	void wait_reached() const {
		wait_until("the request reaches the gate", [this] { return state_->reached.load(); });
	}
	void open() {
		if (!state_->opened.exchange(true)) state_->latch.count_down();
	}
	Handler before(Handler next) {
		return [state = state_, next = std::move(next)](const app::OutboundRequest& r) {
			state->reached = true;
			state->latch.wait();
			return next(r);
		};
	}
	Gate() = default;
	Gate(const Gate&) = delete;
	Gate& operator=(const Gate&) = delete;
	~Gate() { open(); }

private:
	struct State {
		std::atomic<bool> opened = false, reached = false;
		std::latch latch{1};
	};
	std::shared_ptr<State> state_ = std::make_shared<State>();
};

Json context(const std::string& chain, std::int64_t wait_ms = 1000) { return Json{{"chain", chain}, {"call", "1"}, {"unitLimit", 256}, {"waitMs", wait_ms}}; }
Reply begin(const std::string& user, const std::string& path, Json fields, const Json& ctx, const std::string& origin = frontend) {
	fields["ctx"] = ctx;
	Headers headers{{"Authorization", "Bearer " + world().token_for(user)}, {"Content-Type", "application/json"}};
	if (!origin.empty()) headers.emplace_back("Origin", origin);
	return request(http::verb::post, "/api/glab-membership/" + path, headers, lapilli::json::stringify(fields));
}
Reply read_chain(const std::string& user, const std::string& chain, std::uint64_t after = 0) {
	return request(http::verb::get, "/api/chains/" + chain + "/1?afterSeq=" + std::to_string(after), {{"Authorization", "Bearer " + world().token_for(user)}});
}
/** 終わるまで読み直す。 */
Json finished(const std::string& user, const std::string& chain) {
	for (int i = 0; i < 500; ++i) {
		const auto r = read_chain(user, chain);
		LAPILLI_CHECK_EQ(r.status, 200);
		if (r.body.at("chainState") != "pending") return r.body;
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	throw std::runtime_error("the chain did not finish");
}
std::string code(const Reply& r) { return std::to_string(r.status) + " " + r.body.at("error").at("code").get<std::string>(); }
/** 段の "<名前>" ごとの状態と理由。 */
std::map<std::string, std::string> steps(const Json& envelope) {
	std::map<std::string, std::string> out;
	for (const auto& row : envelope.at("trace")) {
		out[row.at("name").get<std::string>()] = row.at("status").get<std::string>() + (row.contains("error") ? " " + row.at("error").at("kind").get<std::string>() : "");
	}
	return out;
}
std::string recorded_error() { return world().db.query("SELECT github_sync_error FROM glab_memberships WHERE user_id = $1", {bob}).rows.at(0).at(0).value_or("(none)"); }

struct Screen {
	asio::io_context io;
	websocket::stream<tcp::socket> ws{io};

	explicit Screen(const std::string& user) {
		ws.next_layer().connect({asio::ip::make_address("127.0.0.1"), world().port});
		timeval limit{.tv_sec = 5, .tv_usec = 0};
		::setsockopt(ws.next_layer().native_handle(), SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
		ws.set_option(websocket::stream_base::decorator([token = world().token_for(user)](websocket::request_type& r) { r.set(http::field::sec_websocket_protocol, "bearer, " + token); }));
		ws.handshake("127.0.0.1", "/auth");
		LAPILLI_CHECK_EQ(next().at("type"), Json("connected"));
	}
	Json next() {
		while (true) {
			beast::flat_buffer buffer;
			ws.read(buffer);
			auto message = lapilli::json::parse(beast::buffers_to_string(buffer.data()));
			if (message.at("type") != "ping") return message;
		}
	}
	void send(const Json& message) { ws.write(asio::buffer(lapilli::json::stringify(message))); }
	int closed_with() {
		try {
			while (true) next();
		} catch (const boost::system::system_error&) {
		}
		return ws.reason().code;
	}
};

} // namespace

World& test::world() {
	static World w(prepare);
	return w;
}

LAPILLI_TEST("すぐ終われば、1 回の応答で段の結果まで返る。同じ chain の出し直しは二度動かない") {
	github_ok();
	not_recorded();
	const auto chain = app::random_uuid();
	const auto r = begin(alice, "join", Json{{"userId", bob}}, context(chain, 10'000));
	LAPILLI_CHECK_EQ(r.status, 200);
	LAPILLI_CHECK_EQ(r.body.at("chainState"), Json("succeeded"));
	LAPILLI_CHECK_EQ(r.body.at("data"), (Json{{"status", "student"}, {"github", Json{{"kind", "synced"}, {"login", "Bob-Login"}}}}));
	LAPILLI_CHECK_EQ(steps(r.body), (std::map<std::string, std::string>{{"glab-membership-sync", "succeeded"}, {"record", "succeeded"}, {"github", "succeeded"}, {"token", "succeeded"}, {"login", "succeeded"},
	                                                                    {"leave", "succeeded"}, {"enter", "succeeded"}, {"note", "succeeded"}}));
	const auto sent = world().network.sent().size();
	const auto again = begin(alice, "join", Json{{"userId", bob}}, context(chain, 10'000));
	LAPILLI_CHECK(again.status == 200 && again.body.at("data") == r.body.at("data") && world().network.sent().size() == sent);
	LAPILLI_CHECK_EQ(code(begin(alice, "join", Json{{"userId", admin}}, context(chain))), std::string("409 CHAIN_CONFLICT"));
	// 監査には、始めた人と操作が 1 行だけ残る。
	const auto log = world().db.query("SELECT user_id::text, status, params::text FROM operation_logs WHERE method = 'Glab_membership.Join'");
	LAPILLI_CHECK_EQ(log.size(), std::size_t{1});
	LAPILLI_CHECK(log.rows[0][0] == alice && log.rows[0][1] == "ok" && lapilli::json::parse(*log.rows[0][2]) == (Json{{"userId", bob}}));

	// 新しい chain なら別の操作。今の区分では入会できないことが、段の理由で分かる。
	const auto refused = begin(alice, "join", Json{{"userId", bob}}, context(app::random_uuid(), 10'000));
	LAPILLI_CHECK(refused.status == 200 && refused.body.at("chainState") == "failed" && steps(refused.body).at("record") == "failed transition-invalid" && steps(refused.body).at("note") == "skipped");
	const auto synced = begin(alice, "sync", Json{{"userId", bob}}, context(app::random_uuid(), 10'000));
	LAPILLI_CHECK_EQ(synced.body.at("data"), (Json{{"github", Json{{"kind", "synced"}, {"login", "Bob-Login"}}}}));
}

LAPILLI_TEST("始める前に、出した画面、本人、権限、項目を確かめる") {
	const auto fresh = [] { return context(app::random_uuid()); };
	const Json target{{"userId", bob}};
	LAPILLI_CHECK_EQ(code(begin(alice, "join", target, fresh(), "https://evil.example")), std::string("403 CHAIN_FORBIDDEN"));
	LAPILLI_CHECK_EQ(code(begin(alice, "join", target, fresh(), "")), std::string("403 CHAIN_FORBIDDEN"));
	LAPILLI_CHECK_EQ(request(http::verb::post, "/api/glab-membership/join", {{"Origin", frontend}}, "{}").status, 401);
	const auto denied = begin(bob, "join", Json{{"userId", alice}}, fresh());
	LAPILLI_CHECK(code(denied) == "403 FORBIDDEN" && denied.body.at("error").at("message") == "GLab leader or above is required");
	LAPILLI_CHECK_EQ(code(begin(alice, "join", Json{{"userId", alice}}, fresh())), std::string("403 FORBIDDEN"));
	LAPILLI_CHECK_EQ(code(begin(alice, "join", Json{{"userId", "x"}}, fresh())), std::string("400 INVALID_REQUEST"));
	LAPILLI_CHECK_EQ(code(begin(alice, "apply-org-settings", Json::object(), fresh())), std::string("403 FORBIDDEN"));
	auto other = fresh();
	other["call"] = "1.1";
	LAPILLI_CHECK_EQ(code(begin(alice, "join", target, other)), std::string("400 CHAIN_INVALID_ARGUMENT"));
	LAPILLI_CHECK_EQ(code(begin(alice, "join", target, context("not-a-uuid"))), std::string("400 CHAIN_INVALID_ARGUMENT"));
	LAPILLI_CHECK_EQ(code(read_chain(alice, app::random_uuid())), std::string("404 CHAIN_NOT_FOUND"));
	LAPILLI_CHECK_EQ(request(http::verb::post, "/api/glab-membership/unknown", {{"Origin", frontend}}, "{}").status, 404);
}

LAPILLI_TEST("GitHub が遅ければ途中で答え、続きは WebSocket に届く。同じ接続のほかの操作は止まらない") {
	github_ok();
	not_recorded();
	Gate gate;
	world().network.on(api + "/user/7", gate.before(answers(200, Json{{"login", "Bob-Login"}})));
	const auto chain = app::random_uuid();
	const auto r = begin(alice, "join", Json{{"userId", bob}}, context(chain, 50));
	LAPILLI_CHECK(r.status == 200 && r.body.at("chainState") == "pending");
	gate.wait_reached();
	const auto midway = read_chain(alice, chain).body;
	LAPILLI_CHECK(steps(midway).at("record") == "succeeded" && steps(midway).at("login") == "running");

	// 同じ人への次の操作は、終わるまで断る。知らない人には、あることも教えない。
	LAPILLI_CHECK_EQ(code(begin(admin, "sync", Json{{"userId", bob}}, context(app::random_uuid()))), std::string("429 CHAIN_BUSY"));
	LAPILLI_CHECK_EQ(code(read_chain(admin, chain)), std::string("404 CHAIN_NOT_FOUND"));

	Screen screen(alice);
	screen.send(Json{{"type", "chain.read"}, {"requestId", 1}, {"chain", chain}, {"call", "1"}, {"afterSeq", midway.at("seq")}});
	const auto first = screen.next();
	LAPILLI_CHECK(first.at("type") == "chain.response" && first.at("requestId") == 1 && first.at("envelope").at("chainState") == "pending");
	screen.send(Json{{"type", "module_request"}, {"module", "profile"}, {"action", "get"}, {"payload", Json::object()}});
	LAPILLI_CHECK_EQ(screen.next().at("type"), Json("module_response"));
	screen.send(Json{{"type", "chain.cancel"}, {"requestId", 2}, {"chain", chain}, {"call", "1"}, {"cancelId", "c1"}, {"reason", "user"}});
	auto cancel = screen.next();
	LAPILLI_CHECK(cancel.at("type") == "chain.error" && cancel.at("requestId") == 2 && cancel.at("code") == "CHAIN_CANCEL_UNSUPPORTED");

	gate.open();
	Json last;
	do {
		last = screen.next();
		LAPILLI_CHECK(last.at("type") == "chain.push" && last.at("requestId") == 1);
	} while (last.at("envelope").at("chainState") == "pending");
	LAPILLI_CHECK_EQ(last.at("envelope").at("data").at("github").at("kind"), Json("synced"));
	// 終わった番号は、また使える。
	screen.send(Json{{"type", "chain.read"}, {"requestId", 1}, {"chain", chain}, {"call", "1"}, {"afterSeq", 0}});
	LAPILLI_CHECK_EQ(screen.next().at("envelope").at("chainState"), Json("succeeded"));
}

LAPILLI_TEST("決まりに無いチェーンのメッセージと、使い回した番号では、接続を切る") {
	github_ok();
	Screen unknown(alice);
	unknown.send(Json{{"type", "chain.start"}, {"requestId", 1}});
	LAPILLI_CHECK_EQ(unknown.closed_with(), 1008);
	Screen other(alice);
	other.send(Json{{"type", "something_else"}});
	other.send(Json{{"type", "chain.read"}, {"requestId", 3}, {"chain", "x"}});
	const auto refused = other.next();
	LAPILLI_CHECK(refused.at("type") == "chain.error" && refused.at("requestId") == 3 && refused.at("code") == "CHAIN_INVALID_ARGUMENT");

	Gate gate;
	world().network.on(api + "/user/7", gate.before(answers(200, Json{{"login", "Bob-Login"}})));
	const auto chain = app::random_uuid();
	begin(alice, "sync", Json{{"userId", bob}}, context(chain, 20));
	const Json again{{"type", "chain.read"}, {"requestId", 5}, {"chain", chain}, {"call", "1"}, {"afterSeq", 0}};
	other.send(again);
	LAPILLI_CHECK_EQ(other.next().at("type"), Json("chain.response"));
	other.send(again);
	LAPILLI_CHECK_EQ(other.closed_with(), 1008);
	gate.open();
	finished(alice, chain);
}

LAPILLI_TEST("GitHub の失敗は、記録を戻さず、段と記録に理由を残す") {
	github_ok();
	not_recorded();
	world().network.on(teams + "alumni/memberships/Bob-Login", answers(500));
	const auto r = begin(alice, "join", Json{{"userId", bob}}, context(app::random_uuid(), 10'000));
	LAPILLI_CHECK_EQ(r.body.at("chainState"), Json("succeeded"));
	LAPILLI_CHECK_EQ(r.body.at("data"), (Json{{"status", "student"}, {"github", Json{{"kind", "failed"}, {"error", "GitHub team remove failed (500)"}}}}));
	LAPILLI_CHECK(steps(r.body).at("leave") == "failed refused" && steps(r.body).at("enter") == "skipped" && steps(r.body).at("github") == "failed child-failed");
	LAPILLI_CHECK_EQ(recorded_error(), std::string("GitHub team remove failed (500)"));
}

LAPILLI_TEST("権限が変わった人の仕事は次の段を始めず、反映が途中なことを記録に残す") {
	github_ok();
	not_recorded();
	Gate gate;
	world().network.on(api + "/user/7", gate.before(answers(200, Json{{"login", "Bob-Login"}})));
	const auto chain = app::random_uuid();
	begin(alice, "join", Json{{"userId", bob}}, context(chain, 20));
	gate.wait_reached(); // 記録の段は終わっている
	world().registry.close_user(alice, "Account access changed");
	gate.open();
	const auto done = finished(alice, chain);
	LAPILLI_CHECK_EQ(done.at("chainState"), Json("failed"));
	LAPILLI_CHECK_EQ(done.at("trace").back().at("error").at("kind"), Json("subject-revoked"));
	LAPILLI_CHECK_EQ(recorded_error(), std::string("The GitHub sync was stopped"));
	LAPILLI_CHECK_EQ(world().network.count(teams + "alumni/memberships/Bob-Login"), std::size_t{0});
}

LAPILLI_TEST("照合は束ごとの様子を返し、取り消せる") {
	github_ok();
	not_recorded();
	auto& db = world().db;
	db.query("INSERT INTO users (id, login, display_name, access_status, github_id) SELECT gen_random_uuid(), 'm' || n, 'm' || n, 'active', 1000 + n FROM generate_series(1, 60) n");
	db.query("INSERT INTO organization_members (organization_id, user_id, role) SELECT $1, id, 'member' FROM users WHERE github_id > 1000", {organization});
	db.query("INSERT INTO glab_memberships (organization_id, user_id, status, joined_at, updated_by) SELECT $1, id, 'student', now(), $2 FROM users WHERE github_id > 1000", {organization, admin});
	for (int n = 1; n <= 60; ++n) world().network.on(api + "/user/" + std::to_string(1000 + n), answers(200, Json{{"login", "m" + std::to_string(n)}}));
	const auto r = begin(alice, "reconcile", Json::object(), context(app::random_uuid(), 10'000));
	LAPILLI_CHECK_EQ(r.body.at("chainState"), Json("succeeded"));
	LAPILLI_CHECK_EQ(r.body.at("data").at("discrepancies").size(), std::size_t{60});
	std::size_t batches = 0;
	for (const auto& row : r.body.at("trace")) batches += row.at("name") == "login-batch" ? 1 : 0;
	LAPILLI_CHECK_EQ(batches, std::size_t{2});

	world().network.on(api + "/user/1003", answers(403));
	const auto failed = begin(alice, "reconcile", Json::object(), context(app::random_uuid(), 10'000));
	LAPILLI_CHECK(failed.body.at("chainState") == "failed" && steps(failed.body).at("logins") == "failed child-failed" && steps(failed.body).at("student-team") == "succeeded" && steps(failed.body).at("compare") == "skipped");

	Gate gate;
	world().network.on(api + "/user/1003", gate.before(answers(200, Json{{"login", "m3"}})));
	const auto chain = app::random_uuid();
	LAPILLI_CHECK_EQ(begin(alice, "reconcile", Json::object(), context(chain, 20)).body.at("chainState"), Json("pending"));
	LAPILLI_CHECK_EQ(code(begin(admin, "reconcile", Json::object(), context(app::random_uuid()))), std::string("429 CHAIN_BUSY"));
	const auto stop = request(http::verb::post, "/api/chains/" + chain + "/1/cancel", {{"Origin", frontend}, {"Authorization", "Bearer " + world().token_for(alice)}},
	                          lapilli::json::stringify(Json{{"cancelId", "c1"}, {"reason", "user"}}));
	LAPILLI_CHECK(stop.status == 200 && stop.body.at("disposition") == "requested");
	gate.open();
	LAPILLI_CHECK_EQ(finished(alice, chain).at("chainState"), Json("cancelled"));
}

LAPILLI_TEST("一度に照合できる人数を超えたら、GitHub に聞かずにすぐ断る") {
	github_ok();
	auto& db = world().db;
	db.query("INSERT INTO users (id, login, display_name, access_status, github_id) SELECT gen_random_uuid(), 'x' || n, 'x' || n, 'active', 5000 + n FROM generate_series(1, 401) n");
	db.query("INSERT INTO organization_members (organization_id, user_id, role) SELECT $1, id, 'member' FROM users WHERE github_id > 5000", {organization});
	db.query("INSERT INTO glab_memberships (organization_id, user_id, status, joined_at, updated_by) SELECT $1, id, 'student', now(), $2 FROM users WHERE github_id > 5000", {organization, admin});
	const auto r = begin(alice, "reconcile", Json::object(), context(app::random_uuid(), 5000));
	LAPILLI_CHECK_EQ(r.body.at("chainState"), Json("failed"));
	LAPILLI_CHECK_EQ(steps(r.body).at("logins"), std::string("failed unit-limit"));
	db.query("DELETE FROM glab_memberships WHERE user_id IN (SELECT id FROM users WHERE github_id > 5000)");
	db.query("DELETE FROM organization_members WHERE user_id IN (SELECT id FROM users WHERE github_id > 5000)");
	db.query("DELETE FROM users WHERE github_id > 5000");
}

LAPILLI_TEST("組織の設定は管理者だけが反映でき、失敗した段が分かる") {
	github_ok();
	LAPILLI_CHECK_EQ(begin(admin, "apply-org-settings", Json::object(), context(app::random_uuid(), 10'000)).body.at("data"), (Json{{"ok", true}}));
	world().network.on(api + "/orgs/glab-org", answers(403));
	const auto failed = begin(admin, "apply-org-settings", Json::object(), context(app::random_uuid(), 10'000));
	LAPILLI_CHECK(failed.body.at("chainState") == "failed" && steps(failed.body).at("patch") == "failed refused");
}

LAPILLI_TEST("記録を持つプロセスは一つだけで、替わると、終わった操作は同じ答え、途中だった操作は interrupted になる") {
	auto& w = world();
	github_ok();
	not_recorded();
	const auto done = app::random_uuid(), half = app::random_uuid();
	const auto before = begin(alice, "join", Json{{"userId", bob}}, context(done, 10'000));
	Gate gate;
	w.network.on(api + "/user/7", gate.before(answers(200, Json{{"login", "Bob-Login"}})));
	LAPILLI_CHECK_EQ(begin(alice, "sync", Json{{"userId", bob}}, context(half, 20)).body.at("chainState"), Json("pending"));
	wait_until("the running step is stored", [&] {
		return w.db.query(R"(SELECT 1 FROM process_chains WHERE chain = $1 AND jsonb_path_exists(record, '$.** ? (@.name == "login" && @.status == "running")'))", {half}).rows.size() == 1;
	});

	// 同じ DB を使う、二つ目のプロセスの代わり。
	app::chain::Service next(w.db, w.config, *w.dispatcher);
	app::glab::register_chains(next, *w.glab);
	next.start();
	const auto ask_next = [&](const std::string& method, const std::string& path, const Json& body = {}) {
		std::promise<portus::ChainHttpAnswer> answer;
		lapilli::http::ServerRequest r;
		r.method = method;
		r.path = path;
		if (method == "GET") r.query = "afterSeq=0";
		if (method == "POST") r.body = lapilli::json::stringify(body);
		r.headers = {{"authorization", "Bearer " + w.token_for(alice)}, {"origin", frontend}};
		next.handle(r, {}, [&answer](portus::ChainHttpAnswer a) { answer.set_value(std::move(a)); });
		const auto got = answer.get_future().get();
		Reply out;
		out.status = got.status;
		out.body = lapilli::json::parse(got.body);
		return out;
	};
	const auto read = [&](const std::string& chain) { return ask_next("GET", "/api/chains/" + chain + "/1"); };

	// 一つ目が動いている間、二つ目はチェーンの要求だけを断り、一つ目の仕事には触らない。
	const std::string refused = "503 CHAIN_UNAVAILABLE";
	LAPILLI_CHECK_EQ(code(read(done)), refused);
	LAPILLI_CHECK_EQ(code(ask_next("POST", "/api/glab-membership/sync", Json{{"userId", bob}, {"ctx", context(app::random_uuid())}})), refused);
	LAPILLI_CHECK_EQ(code(ask_next("POST", "/api/glab-membership/reconcile", Json{{"ctx", context(app::random_uuid())}})), refused); // 記録を残さない操作
	LAPILLI_CHECK_EQ(code(ask_next("POST", "/api/chains/" + half + "/1/cancel", Json{{"cancelId", "c1"}, {"reason", "user"}})), refused);
	LAPILLI_CHECK_EQ(read_chain(alice, half).body.at("chainState"), Json("pending"));

	// 一つ目が置き場の接続を失うと、チェーンの要求だけを断る (答えを待っていた要求は app_chain_tests)。
	const auto stored = [&] { return w.db.query("SELECT record::text FROM process_chains WHERE chain = $1", {half}).rows.at(0).at(0).value(); };
	w.db.query("SELECT pg_terminate_backend(pid) FROM pg_locks WHERE locktype = 'advisory' AND objsubid = 2 AND granted");
	wait_until("the first process gives up its chains", [&] { return !w.chains->desk().serving(); });
	LAPILLI_CHECK_EQ(code(read_chain(alice, half)), refused);
	LAPILLI_CHECK_EQ(code(begin(alice, "sync", Json{{"userId", bob}}, context(app::random_uuid()))), refused);
	LAPILLI_CHECK(w.command(alice, "profile", "get", Json::object()).is_object()); // ほかの操作は動く

	// 空いた置き場を二つ目が開く。止まったという答えも、記録し終えてから返る。
	wait_until("the second process takes the records", [&] { return next.desk().serving(); });
	const auto kept = read(done).body.at("data"); // DB は項目の順を保たない
	LAPILLI_CHECK(kept.at("status") == "student" && kept.at("github") == before.body.at("data").at("github"));
	Json stopped;
	wait_until("the interrupted answer is stored", [&] { return (stopped = read(half).body).at("chainState") != "pending"; });
	LAPILLI_CHECK_EQ(stopped.at("chainState"), Json("failed"));
	LAPILLI_CHECK(steps(stopped).at("login") == "failed interrupted" && steps(stopped).at("note") == "skipped");

	// 一つ目の仕事が後から進んでも、二つ目の記録を書き換えない。
	const auto kept_record = stored();
	gate.open();
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	LAPILLI_CHECK_EQ(stored(), kept_record);
}

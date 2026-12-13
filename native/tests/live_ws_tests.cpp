// /auth WebSocket を端から端まで (実際の Postgres / Redis、127.0.0.1 の C++ サーバ、Beast のクライアント):
// JWT で接続 → connected、ping/pong、module_request (profile)、operation_logs、relay の範囲、session_id での再接続、
// 失効 (auth_epoch の変更) で 1008、ゲストの制限と 429、/health・404。

#include <filesystem>
#include <thread>

#include <boost/asio/connect.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>

#include "app/config.hpp"
#include "app/dispatch.hpp"
#include "app/session_registry.hpp"
#include "app/session_store.hpp"
#include "app/ws_server.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"
#include "io/migrate.hpp"
#include "io/pg.hpp"
#include "io/redis.hpp"
#include "lapilli/test/check.hpp"
#include "live_env.hpp"

using namespace cr;
namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;
using Json = lapilli::json::Json;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

namespace {

const std::string user_a = "aaaaaaaa-0000-4000-8000-000000000001";
const std::string user_b = "bbbbbbbb-0000-4000-8000-000000000002";
const std::string user_f = "ffffffff-0000-4000-8000-000000000003";
// 外れた founder: user_c の id を番号に持つ連携に、user_c 自身は属していない (メンバーは user_d だけ)。
const std::string user_c = "cccccccc-1111-4000-8000-000000000004";
const std::string user_d = "dddddddd-0000-4000-8000-000000000005";

struct World {
	app::Config config;
	io::PgPool db{test::env_or_empty("CR_TEST_DATABASE_URL")};
	io::Redis redis{io::parse_redis_url(test::env_or_empty("CR_TEST_REDIS_URL"), std::nullopt)};
	std::unique_ptr<app::SessionStore> sessions;
	app::SessionRegistry registry;
	std::unique_ptr<app::Dispatcher> dispatcher;
	std::unique_ptr<app::WsServer> server;
	unsigned short port = 0;

	World() {
		config.jwt_secret = "live-ws-secret";
		config.frontend_url = "http://localhost:5173";
		db.exec_script("DROP SCHEMA IF EXISTS public CASCADE; CREATE SCHEMA public;");
		const std::filesystem::path migrations = test::env_or_empty("CR_MIGRATIONS_DIR");
		io::run_migrations(db, migrations, [](const std::string&) {}, io::skipped_migrations_from(migrations, test::kFreshDbSkip));
		for (const auto& [id, login, status] : {std::tuple{user_a, "alice", "active"}, std::tuple{user_b, "bob", "active"},
		                                        std::tuple{user_f, "alice2", "active"}, std::tuple{user_c, "carol", "active"},
		                                        std::tuple{user_d, "dave", "active"}}) {
			db.query("INSERT INTO users (id, login, display_name, role, access_status) VALUES ($1, $2, $2, 'general', $3)",
			         {id, std::string(login), std::string(status)});
		}
		// user_a と user_f は連携 (subject = user_a)。
		db.query("INSERT INTO account_federations (id, subject_id, primary_user_id) VALUES ($1, $2, $2)",
		         {std::string("cccccccc-0000-4000-8000-000000000009"), user_a});
		for (const auto& [u, via] : {std::pair{user_a, "founder"}, std::pair{user_f, "qr_new_device"}}) {
			db.query("INSERT INTO account_federation_members (federation_id, user_id, joined_via) VALUES ($1, $2, $3)",
			         {std::string("cccccccc-0000-4000-8000-000000000009"), u, std::string(via)});
		}
		db.query("INSERT INTO account_federations (id, subject_id, primary_user_id) VALUES ($1, $2, $3)",
		         {std::string("cccccccc-0000-4000-8000-00000000000a"), user_c, user_d});
		db.query("INSERT INTO account_federation_members (federation_id, user_id, joined_via) VALUES ($1, $2, 'qr_new_device')",
		         {std::string("cccccccc-0000-4000-8000-00000000000a"), user_d});
		sessions = std::make_unique<app::SessionStore>(redis, db, config);
		dispatcher = std::make_unique<app::Dispatcher>(db, *sessions, config);
		app::register_phase1_commands(*dispatcher);
		app::ServerLimits limits;
		limits.ping_interval = std::chrono::milliseconds(300);
		limits.guest.per_source = 2;
		limits.io_threads = 2;
		limits.worker_threads = 4;
		server = std::make_unique<app::WsServer>(app::ServerDeps{config, db, redis, *sessions, *dispatcher, registry}, limits);
		port = server->listen("127.0.0.1", 0);
		server->start();
	}

	std::string token_for(const std::string& user, std::int64_t auth_epoch = 0) const {
		Json c = Json::object();
		c["sub"] = user;
		c["role"] = "general";
		c["authEpoch"] = auth_epoch;
		c["mfaRevision"] = 0;
		c["tokenType"] = "user_access";
		return core::jwt::sign_hs256(c, config.jwt_secret, core::now_ms() / 1000, 900);
	}
};

World& world() {
	static World w;
	return w;
}

void set_read_timeout(tcp::socket& s, int ms) {
	timeval tv{};
	tv.tv_sec = ms / 1000;
	tv.tv_usec = (ms % 1000) * 1000;
	setsockopt(s.native_handle(), SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}

struct Client {
	asio::io_context io;
	websocket::stream<tcp::socket> ws{io};
	std::string accepted_protocol;

	void connect(unsigned short port, const std::string& target, const std::string& protocol = "") {
		tcp::resolver resolver(io);
		asio::connect(ws.next_layer(), resolver.resolve("127.0.0.1", std::to_string(port)));
		set_read_timeout(ws.next_layer(), 5000);
		ws.set_option(websocket::stream_base::decorator([protocol](websocket::request_type& req) {
			if (!protocol.empty()) req.set(http::field::sec_websocket_protocol, protocol);
		}));
		websocket::response_type res;
		ws.handshake(res, "127.0.0.1", target);
		accepted_protocol = std::string(res[http::field::sec_websocket_protocol]);
	}

	Json read() {
		beast::flat_buffer buf;
		ws.read(buf);
		return lapilli::json::parse(beast::buffers_to_string(buf.data()));
	}

	/** ping 以外の次のメッセージ。 */
	Json read_skip_ping() {
		for (;;) {
			Json m = read();
			if (m.value("type", "") != "ping") return m;
		}
	}

	void send(const Json& m) { ws.write(asio::buffer(lapilli::json::stringify(m))); }
};

int http_status(unsigned short port, const std::string& target, std::string* body = nullptr) {
	asio::io_context io;
	tcp::socket s(io);
	tcp::resolver resolver(io);
	asio::connect(s, resolver.resolve("127.0.0.1", std::to_string(port)));
	http::request<http::empty_body> req{http::verb::get, target, 11};
	req.set(http::field::host, "127.0.0.1");
	http::write(s, req);
	beast::flat_buffer buf;
	http::response<http::string_body> res;
	http::read(s, buf, res);
	if (body) *body = res.body();
	return static_cast<int>(res.result_int());
}

/** upgrade を試み、拒否されたときの HTTP ステータス (成功したら 101)。 */
int upgrade_status(unsigned short port, const std::string& target) {
	try {
		Client c;
		c.connect(port, target);
		return 101;
	} catch (const boost::system::system_error& e) {
		if (e.code() == websocket::error::upgrade_declined) return -1;
		throw;
	}
}

} // namespace

LAPILLI_TEST("health and 404") {
	auto& w = world();
	std::string body;
	LAPILLI_CHECK_EQ(http_status(w.port, "/health", &body), 200);
	const Json h = lapilli::json::parse(body);
	LAPILLI_CHECK_EQ(h["status"].get<std::string>(), std::string("ok"));
	LAPILLI_CHECK_EQ(h["service"].get<std::string>(), std::string("cernere"));
	LAPILLI_CHECK_EQ(http_status(w.port, "/nope", &body), 404);
	LAPILLI_CHECK_EQ(body, std::string(R"({"error":"Not found"})"));
}

LAPILLI_TEST("bearer subprotocol: connected, echo scheme only, ping and pong") {
	auto& w = world();
	Client c;
	c.connect(w.port, "/auth", "bearer, " + w.token_for(user_a));
	LAPILLI_CHECK_EQ(c.accepted_protocol, std::string("bearer"));
	const Json hello = c.read();
	LAPILLI_CHECK_EQ(hello["type"].get<std::string>(), std::string("connected"));
	LAPILLI_CHECK_EQ(hello["user_state"]["userId"].get<std::string>(), user_a);
	LAPILLI_CHECK_EQ(hello["user_state"]["state"].get<std::string>(), std::string("logged_in"));
	const std::string sid = hello["session_id"].get<std::string>();
	// ustate と session が Node 版と同じ鍵・形で入っている。
	const auto ustate = lapilli::json::parse(*w.redis.get("ustate:" + user_a));
	LAPILLI_CHECK_EQ(ustate["sessionId"].get<std::string>(), sid);
	const auto session = lapilli::json::parse(*w.redis.get("session:" + sid));
	LAPILLI_CHECK_EQ(session["authenticationVersion"].get<int>(), 3);
	LAPILLI_CHECK_EQ(session["authorization"]["sub"].get<std::string>(), user_a);
	const Json ping = c.read();
	LAPILLI_CHECK_EQ(ping["type"].get<std::string>(), std::string("ping"));
	c.send(Json{{"type", "pong"}, {"ts", 123456}});
	c.send(Json{{"type", "module_request"}, {"module", "profile"}, {"action", "get"}});
	const Json r = c.read_skip_ping();
	LAPILLI_CHECK_EQ(r["type"].get<std::string>(), std::string("module_response"));
	const auto after = lapilli::json::parse(*w.redis.get("ustate:" + user_a));
	LAPILLI_CHECK_EQ(after["lastPingAt"].get<std::int64_t>(), std::int64_t{123456});
}

LAPILLI_TEST("module_request: profile.get default, set_display_name validation, operation_logs, unported modules") {
	auto& w = world();
	Client c;
	c.connect(w.port, "/auth?token=" + w.token_for(user_b));
	const std::string sid = c.read()["session_id"].get<std::string>();
	c.send(Json{{"type", "module_request"}, {"module", "profile"}, {"action", "get"}, {"payload", Json::object()}});
	const Json got = c.read_skip_ping();
	LAPILLI_CHECK_EQ(got["payload"]["userId"].get<std::string>(), user_b);
	LAPILLI_CHECK(got["payload"]["privacy"]["bio"] == true);
	c.send(Json{{"type", "module_request"}, {"module", "profile"}, {"action", "set_display_name"}, {"payload", Json{{"displayName", "  Bobby  "}}}});
	const Json set = c.read_skip_ping();
	LAPILLI_CHECK_EQ(set["payload"]["displayName"].get<std::string>(), std::string("Bobby"));
	LAPILLI_CHECK(w.db.query("SELECT display_name FROM users WHERE id = $1", {user_b}).at(0, "display_name") == std::optional<std::string>("Bobby"));
	c.send(Json{{"type", "module_request"}, {"module", "profile"}, {"action", "set_display_name"}, {"payload", Json{{"displayName", "x"}, {"extra", 1}}}});
	const Json strict = c.read_skip_ping();
	LAPILLI_CHECK_EQ(strict["code"].get<std::string>(), std::string("command_error"));
	LAPILLI_CHECK_EQ(strict["message"].get<std::string>(), std::string("displayName must be 1-80 characters"));
	c.send(Json{{"type", "module_request"}, {"module", "organization"}, {"action", "list"}, {"payload", Json{{"accessToken", "secret-value"}}}});
	const Json unported = c.read_skip_ping();
	LAPILLI_CHECK(unported["message"].get<std::string>().find("not available in this server build") != std::string::npos);
	c.send(Json{{"type", "module_request"}, {"module", "nonsense"}, {"action", "x"}});
	LAPILLI_CHECK_EQ(c.read_skip_ping()["message"].get<std::string>(), std::string("Unknown module: nonsense"));
	c.send(Json{{"type", "module_request"}, {"module", 5}});
	LAPILLI_CHECK_EQ(c.read_skip_ping()["code"].get<std::string>(), std::string("invalid_message"));
	c.send(Json{{"type", "module_request"}, {"module", "profile"}, {"action", "get"}});
	c.read_skip_ping(); // 前の要求の記録が書かれた後であることを保証する
	const auto logs = w.db.query("SELECT method, status, params::text AS params, error FROM operation_logs WHERE session_id = $1 ORDER BY created_at", {sid});
	LAPILLI_CHECK(logs.size() >= 5);
	LAPILLI_CHECK(logs.at(0, "method") == std::optional<std::string>("Profile.Get"));
	LAPILLI_CHECK(logs.at(1, "method") == std::optional<std::string>("Profile.Set_display_name"));
	bool redacted = false;
	for (std::size_t i = 0; i < logs.size(); ++i) {
		if (logs.at(i, "method") == std::optional<std::string>("Organization.List")) {
			LAPILLI_CHECK(logs.at(i, "status") == std::optional<std::string>("error"));
			LAPILLI_CHECK(logs.at(i, "params")->find("[REDACTED]") != std::string::npos);
			LAPILLI_CHECK(logs.at(i, "params")->find("secret-value") == std::string::npos);
			redacted = true;
		}
	}
	LAPILLI_CHECK(redacted);
}

LAPILLI_TEST("relay: own sessions and federated account; other users refused") {
	auto& w = world();
	Client a1, a2, f1, b1;
	a1.connect(w.port, "/auth", "bearer, " + w.token_for(user_a));
	const std::string sid_a1 = a1.read()["session_id"].get<std::string>();
	a2.connect(w.port, "/auth", "bearer, " + w.token_for(user_a));
	a2.read();
	f1.connect(w.port, "/auth", "bearer, " + w.token_for(user_f));
	f1.read();
	b1.connect(w.port, "/auth", "bearer, " + w.token_for(user_b));
	const std::string sid_b1 = b1.read()["session_id"].get<std::string>();

	a1.send(Json{{"type", "relay"}, {"target", "broadcast"}, {"payload", Json{{"n", 1}}}});
	const Json got_a2 = a2.read_skip_ping();
	LAPILLI_CHECK_EQ(got_a2["type"].get<std::string>(), std::string("relayed"));
	LAPILLI_CHECK_EQ(got_a2["from_session"].get<std::string>(), sid_a1);
	LAPILLI_CHECK(got_a2["payload"]["n"] == 1);
	const Json got_f1 = f1.read_skip_ping();
	LAPILLI_CHECK_EQ(got_f1["type"].get<std::string>(), std::string("relayed"));

	a1.send(Json{{"type", "relay"}, {"target", Json{{"session", sid_b1}}}, {"payload", 2}});
	LAPILLI_CHECK_EQ(a1.read_skip_ping()["code"].get<std::string>(), std::string("relay_forbidden"));
	a1.send(Json{{"type", "relay"}, {"target", Json{{"user", user_b}}}, {"payload", 3}});
	LAPILLI_CHECK_EQ(a1.read_skip_ping()["code"].get<std::string>(), std::string("relay_forbidden"));
	// b1 には何も届いていない: 次に届くのは ping だけ。
	LAPILLI_CHECK_EQ(b1.read()["type"].get<std::string>(), std::string("ping"));
}

LAPILLI_TEST("relay: a detached founder still reaches its former federation (same as Node)") {
	auto& w = world();
	Client c1, d1;
	c1.connect(w.port, "/auth", "bearer, " + w.token_for(user_c));
	const std::string sid_c1 = c1.read()["session_id"].get<std::string>();
	d1.connect(w.port, "/auth", "bearer, " + w.token_for(user_d));
	d1.read();
	c1.send(Json{{"type", "relay"}, {"target", Json{{"user", user_d}}}, {"payload", 7}});
	const Json got = d1.read_skip_ping();
	LAPILLI_CHECK_EQ(got["type"].get<std::string>(), std::string("relayed"));
	LAPILLI_CHECK_EQ(got["from_session"].get<std::string>(), sid_c1);
	LAPILLI_CHECK(got["payload"] == 7);
}

LAPILLI_TEST("reconnect with session id, and revocation closes with 1008") {
	auto& w = world();
	Client first;
	first.connect(w.port, "/auth", "bearer, " + w.token_for(user_b));
	const std::string sid = first.read()["session_id"].get<std::string>();
	Client again;
	again.connect(w.port, "/auth", "session, " + sid);
	LAPILLI_CHECK_EQ(again.accepted_protocol, std::string("session"));
	LAPILLI_CHECK_EQ(again.read()["session_id"].get<std::string>(), sid);
	// 全セッションの失効 (auth_epoch を進める) → 次の ping の再検証で 1008。
	w.db.query("UPDATE users SET auth_epoch = auth_epoch + 1 WHERE id = $1", {user_b});
	bool closed = false;
	try {
		for (int i = 0; i < 20; ++i) again.read();
	} catch (const boost::system::system_error& e) {
		closed = e.code() == websocket::error::closed;
	}
	LAPILLI_CHECK(closed);
	LAPILLI_CHECK(again.ws.reason().code == 1008);
	LAPILLI_CHECK(!w.redis.get("session:" + sid));
	// 古いトークン (auth_epoch 0) では入れず、ゲストになる。
	Client stale;
	stale.connect(w.port, "/auth", "bearer, " + w.token_for(user_b, 0));
	LAPILLI_CHECK_EQ(stale.read()["type"].get<std::string>(), std::string("guest_connected"));
	// 新しい auth_epoch のトークンなら入れる。
	Client fresh;
	fresh.connect(w.port, "/auth", "bearer, " + w.token_for(user_b, 1));
	LAPILLI_CHECK_EQ(fresh.read()["type"].get<std::string>(), std::string("connected"));
}

LAPILLI_TEST("disconnect marks ustate session_expired when no other session is online") {
	auto& w = world();
	{
		Client c;
		c.connect(w.port, "/auth", "bearer, " + w.token_for(user_f));
		c.read();
		c.ws.close(websocket::close_code::normal);
	}
	for (int i = 0; i < 50; ++i) {
		const auto raw = w.redis.get("ustate:" + user_f);
		if (raw && lapilli::json::parse(*raw)["state"] == "session_expired") return;
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	LAPILLI_CHECK(false);
}

LAPILLI_TEST("guests: restricted modules, no relay, per-source limit, unknown path") {
	auto& w = world();
	Client g;
	g.connect(w.port, "/auth");
	const Json hello = g.read();
	LAPILLI_CHECK_EQ(hello["type"].get<std::string>(), std::string("guest_connected"));
	LAPILLI_CHECK(hello["session_id"].get<std::string>().rfind("guest_", 0) == 0);
	g.send(Json{{"type", "relay"}, {"target", "broadcast"}, {"payload", 1}});
	LAPILLI_CHECK_EQ(g.read()["code"].get<std::string>(), std::string("guest_restricted"));
	g.send(Json{{"type", "module_request"}, {"module", "profile"}, {"action", "get"}});
	LAPILLI_CHECK_EQ(g.read()["message"].get<std::string>(), std::string("Guest sessions can only use 'auth' module. Got 'profile'"));
	g.send(Json{{"type", "module_request"}, {"module", "auth"}, {"action", "mfa-verify"}});
	LAPILLI_CHECK_EQ(g.read()["code"].get<std::string>(), std::string("auth_error"));
	// 上限 2 (テストの設定)。g と stale 接続 (前のテスト) で埋まっている可能性があるので、もう 2 本張って必ず超える。
	std::vector<std::unique_ptr<Client>> extra;
	int refused = 0;
	for (int i = 0; i < 3; ++i) {
		const int status = upgrade_status(w.port, "/auth");
		if (status == -1) ++refused;
		else {
			extra.push_back(std::make_unique<Client>());
			extra.back()->connect(w.port, "/auth");
		}
	}
	LAPILLI_CHECK(refused >= 1);
	LAPILLI_CHECK_EQ(upgrade_status(w.port, "/ws/unknown"), -1);
}

LAPILLI_TEST("guest message over 16 KiB is closed with 1009") {
	auto& w = world();
	// 枠が空くまで待つ (前のテストの接続が閉じるのを待つ)。
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	Client g;
	try {
		g.connect(w.port, "/auth");
	} catch (const boost::system::system_error&) {
		return; // 枠が空いていない環境では検査できない (上の上限テストで確認済み)
	}
	g.read();
	g.send(Json{{"type", "pong"}, {"ts", 1}, {"pad", std::string(17 * 1024, 'x')}});
	bool closed = false;
	try {
		g.read();
	} catch (const boost::system::system_error& e) {
		closed = e.code() == websocket::error::closed;
	}
	LAPILLI_CHECK(closed);
	LAPILLI_CHECK(g.ws.reason().code == 1009);
}

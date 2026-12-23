#include "mail_samples.hpp"
#include <atomic>
#include "ses_mock.hpp"
#include "app/composite.hpp"
#include "app/auth_code.hpp"
#include "composite_samples.hpp"
#include "lapilli/crypto.hpp"
#include "schema_samples.hpp"
#include "core/bcrypt.hpp"
#include "app/passkey.hpp"
// /auth WebSocket を端から端まで (実際の Postgres / Redis、127.0.0.1 の C++ サーバ、Beast のクライアント):
// JWT で接続 → connected、ping/pong、module_request (profile)、operation_logs、relay の範囲、session_id での再接続、
// 失効 (auth_epoch の変更) で 1008、ゲストの制限と 429、/health・404、
// 本人向けモジュール (profile・user・security_event・user_access・device_session.list)、
// /ws/project (project トークン・request_id・世代の入れ替えと期限で 4001・managed_project.list の接続数)。

#include <filesystem>
#include <thread>

#include <boost/asio/connect.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>

#include "app/config.hpp"
#include "app/federation.hpp"
#include "app/dispatch.hpp"
#include "app/mfa.hpp"
#include "app/session_registry.hpp"
#include "app/session_store.hpp"
#include "app/notify.hpp"
#include "app/ws_server.hpp"
#include "core/jwt.hpp"
#include "core/secret_box.hpp"
#include "core/time.hpp"
#include "io/migrate.hpp"
#include "io/pg.hpp"
#include "io/redis.hpp"
#include "lapilli/test/check.hpp"
#include "live_env.hpp"
#include "org_samples.hpp"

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
const std::string user_admin = "eeeeeeee-0000-4000-8000-000000000006";
const std::string user_pending = "eeeeeeee-0000-4000-8000-000000000007";
const std::string user_g = "eeeeeeee-0000-4000-8000-000000000008"; // TOTP を有効にした利用者 (ゲストの昇格)

const std::string totp_secret = app::new_totp_secret();

struct World {
	std::mutex inbox_lock;
	std::string delivered;
	std::atomic_bool fail_alert{false};
	app::MailMessage alert;
	app::Config config;
	io::PgPool db{test::env_or_empty("CR_TEST_DATABASE_URL")};
	io::Redis redis{io::parse_redis_url(test::env_or_empty("CR_TEST_REDIS_URL"), std::nullopt)};
	std::unique_ptr<app::SessionStore> sessions;
	app::SessionRegistry registry;
	app::ProjectRegistry projects;
	app::ProjectDispatcher project_dispatcher;
	std::unique_ptr<app::Dispatcher> dispatcher;
	std::unique_ptr<app::WsServer> server;
	unsigned short port = 0;

	World() {
		config.jwt_secret = "live-ws-secret";
		config.frontend_url = "http://localhost:5173";
		config.secret_key = core::secret_box::decode_key(std::string(32, 'k'));
		db.exec_script("DROP SCHEMA IF EXISTS public CASCADE; CREATE SCHEMA public;");
		const std::filesystem::path migrations = test::env_or_empty("CR_MIGRATIONS_DIR");
		io::run_migrations(db, migrations, [](const std::string&) {}, io::skipped_migrations_from(migrations, test::kFreshDbSkip));
		for (const auto& [id, login, status] : {std::tuple{user_a, "alice", "active"}, std::tuple{user_b, "bob", "active"},
		                                        std::tuple{user_f, "alice2", "active"}, std::tuple{user_c, "carol", "active"},
		                                        std::tuple{user_d, "dave", "active"}}) {
			db.query("INSERT INTO users (id, login, display_name, role, access_status) VALUES ($1, $2, $2, 'general', $3)",
			         {id, std::string(login), std::string(status)});
		}
		db.query("INSERT INTO users (id, login, display_name, role, access_status, email) VALUES ($1, 'root', 'Root', 'admin', 'active', 'root@example.test')",
		         {user_admin});
		db.query("INSERT INTO users (id, login, display_name, role, access_status) VALUES ($1, 'newbie', 'Newbie', 'general', 'pending')",
		         {user_pending});
		db.query("UPDATE users SET email = 'bob@example.test' WHERE id = $1", {user_b});
		db.query("INSERT INTO users (id, login, display_name, role, access_status, email, mfa_enabled, mfa_methods, totp_enabled, totp_secret) "
		         "VALUES ($1, 'gina', 'Gina', 'general', 'active', 'gina@mfa.invalid', true, '[\"totp\"]'::jsonb, true, $2)",
		         {user_g, core::secret_box::encrypt(*config.secret_key, totp_secret)});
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
		db.query("INSERT INTO managed_projects (key, storage_slug, name, client_id, client_secret_hash, credential_generation, schema_definition) "
		         "VALUES ('livews-proj', 'livews_proj', 'WS Project', 'proj-ws', 'x', 2, "
		         "'{\"endpoint\":{\"frontend_url\":\"https://app.example.test\"},\"user_data\":{\"columns\":"
		         "{\"nick\":{\"type\":\"text\",\"module\":\"core\"},\"score\":{\"type\":\"int\",\"description\":\"pts\"}}}}'::jsonb)");
		sessions = std::make_unique<app::SessionStore>(redis, db, config);
		dispatcher = std::make_unique<app::Dispatcher>(db, *sessions, config);
		dispatcher->set_project_registry(&projects);
		dispatcher->set_presence(&registry);
		app::register_commands(*dispatcher);
		app::register_project_ws_commands(project_dispatcher);
		app::ServerLimits limits;
		limits.ping_interval = std::chrono::milliseconds(300);
		limits.project_ping_interval = std::chrono::milliseconds(300);
		limits.guest.per_source = 2;
		limits.io_threads = 2;
		limits.worker_threads = 4;
		auto capture = test::mock_mail(config, [this](const app::MailMessage& msg) {
			std::lock_guard lock(inbox_lock);
			if (msg.subject == sample_alert_subject) {
				if (fail_alert) return false;
				alert = msg;
				return true;
			}
			delivered = msg.subject.substr(msg.subject.size() - 6);
			return true;
		});
		app::notify::register_alert_start(*dispatcher, {db, config, &registry, capture, {}});
		server = std::make_unique<app::WsServer>(app::ServerDeps{config, db, redis, *sessions, *dispatcher, registry, projects, project_dispatcher, capture}, limits);
		port = server->listen("127.0.0.1", 0);
		server->start();
	}

	std::string token_for(const std::string& user, std::int64_t auth_epoch = 0, const std::string& role = "general") const {
		Json c = Json::object();
		c["sub"] = user;
		c["role"] = role;
		c["authEpoch"] = auth_epoch;
		c["mfaRevision"] = 0;
		c["tokenType"] = "user_access";
		return core::jwt::sign_hs256(c, config.jwt_secret, core::now_ms() / 1000, 900);
	}

	std::string project_token(const std::string& client_id, const std::string& key, std::int64_t generation, std::int64_t expires_in = 900) const {
		Json c = Json::object();
		c["sub"] = client_id;
		c["projectKey"] = key;
		c["credentialGeneration"] = generation;
		c["tokenType"] = "project";
		return core::jwt::sign_hs256(c, config.jwt_secret, core::now_ms() / 1000, expires_in);
	}

	/** 今の auth_epoch でのトークン (前のテストが失効させた利用者でも入れる)。 */
	std::string live_token(const std::string& user, const std::string& role = "general") {
		const auto rows = db.query("SELECT auth_epoch::text AS e FROM users WHERE id = $1", {user});
		return token_for(user, std::stoll(rows.at(0, "e").value_or("0")), role);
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

/** upgrade の HTTP ステータス (成功なら 101)。 */
int handshake_status(unsigned short port, const std::string& target, const std::string& protocol = "") {
	asio::io_context io;
	websocket::stream<tcp::socket> ws{io};
	tcp::resolver resolver(io);
	asio::connect(ws.next_layer(), resolver.resolve("127.0.0.1", std::to_string(port)));
	ws.set_option(websocket::stream_base::decorator([protocol](websocket::request_type& req) {
		if (!protocol.empty()) req.set(http::field::sec_websocket_protocol, protocol);
	}));
	websocket::response_type res;
	try {
		ws.handshake(res, "127.0.0.1", target);
	} catch (const boost::system::system_error&) {
	}
	return static_cast<int>(res.result_int());
}

/** 閉じられるまで読み、close code を返す (読めたメッセージは捨てる)。 */
int read_until_closed(Client& c) {
	try {
		for (;;) c.read();
	} catch (const boost::system::system_error&) {
	}
	return static_cast<int>(c.ws.reason().code);
}

/** module_request を送り、ping 以外の次の応答を返す。 */
Json request(Client& c, const std::string& module, const std::string& action, const Json& payload = Json::object(), const std::string& proof = {}) {
	Json m{{"type", "module_request"}, {"module", module}, {"action", action}};
	if (!payload.is_null()) m["payload"] = payload;
	if (!proof.empty()) m["action_proof"] = proof;
	c.send(m);
	return c.read_skip_ping();
}

std::string error_of(const Json& reply) {
	return reply.value("type", "") == "error" ? reply.value("message", "") : std::string("(no error)");
}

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

LAPILLI_TEST("module_request: profile.get default, set_display_name validation, operation_logs, unknown modules") {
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
	c.send(Json{{"type", "module_request"}, {"module", "workload_authority"}, {"action", "list"}, {"payload", Json{{"accessToken", "secret-value"}}}});
	LAPILLI_CHECK_EQ(c.read_skip_ping()["code"].get<std::string>(), std::string("command_error"));
	c.send(Json{{"type", "module_request"}, {"module", "enterprise"}, {"action", "list"}, {"payload", Json{{"accessToken", "secret-value"}}}});
	LAPILLI_CHECK_EQ(c.read_skip_ping()["code"].get<std::string>(), std::string("command_error"));
	c.send(Json{{"type", "module_request"}, {"module", "nonsense"}, {"action", "x"}});
	LAPILLI_CHECK_EQ(c.read_skip_ping()["message"].get<std::string>(), std::string("Unknown module: nonsense"));
	c.send(Json{{"type", "module_request"}, {"module", 5}});
	LAPILLI_CHECK_EQ(c.read_skip_ping()["code"].get<std::string>(), std::string("invalid_message"));
	c.send(Json{{"type", "module_request"}, {"module", "profile"}, {"action", "get"}});
	c.read_skip_ping(); // 前の要求の記録が書かれた後であることを保証する
	const auto logs = w.db.query("SELECT method, status, params::text AS params, error FROM operation_logs WHERE session_id = $1 ORDER BY created_at", {sid});
	LAPILLI_CHECK(logs.size() >= 6);
	LAPILLI_CHECK(logs.at(0, "method") == std::optional<std::string>("Profile.Get"));
	LAPILLI_CHECK(logs.at(1, "method") == std::optional<std::string>("Profile.Set_display_name"));
	// 秘密の名前の項目だけを伏せる。workload_authority は中身を丸ごと伏せる。
	int redacted = 0;
	for (std::size_t i = 0; i < logs.size(); ++i) {
		const bool whole = logs.at(i, "method") == std::optional<std::string>("Workload_authority.List");
		if (!whole && logs.at(i, "method") != std::optional<std::string>("Enterprise.List")) continue;
		LAPILLI_CHECK(logs.at(i, "status") == std::optional<std::string>("error"));
		const Json params = lapilli::json::parse(*logs.at(i, "params"));
		LAPILLI_CHECK(params == (whole ? Json{{"redacted", true}} : Json{{"accessToken", "[REDACTED]"}}));
		++redacted;
	}
	LAPILLI_CHECK_EQ(redacted, 2);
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

LAPILLI_TEST("a disconnect does not expire a connection that starts at the same moment") {
	auto& w = world();
	const std::string user = app::random_uuid();
	const auto connected = [&](const std::string& session) {
		app::UserFullState state;
		state.user_id = user;
		state.session_id = session;
		w.sessions->set_user_state(state);
	};
	const auto now = [&] {
		const auto state = w.sessions->get_user_state(user).value();
		return state.session_id + " " + state.state;
	};
	w.sessions->expire_user_state(user, [] { return false; }); // 記録が無い
	LAPILLI_CHECK(!w.sessions->get_user_state(user));
	connected("old");
	w.sessions->expire_user_state(user, [] { return true; });
	LAPILLI_CHECK_EQ(now(), std::string("old logged_in"));
	// 在席を見た直後に、新しい接続が記録を書いた。
	w.sessions->expire_user_state(user, [&] { connected("new"); return false; });
	LAPILLI_CHECK_EQ(now(), std::string("new logged_in"));
	// 同じセッションで繋ぎ直し、登録だけが先に済んだ。
	int asked = 0;
	w.sessions->expire_user_state(user, [&] { return asked++ > 0; });
	LAPILLI_CHECK_EQ(now(), std::string("new logged_in"));
	w.sessions->expire_user_state(user, [] { return false; });
	LAPILLI_CHECK_EQ(now(), std::string("new session_expired"));
	w.sessions->update_last_ping(user, 5);
	LAPILLI_CHECK(now() == "new session_expired" && w.sessions->get_user_state(user)->last_ping_at == 5);
	LAPILLI_CHECK(w.redis.command({"TTL", "ustate:" + user}).integer > 600'000);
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
	// A different connection's session may still have a positive TTL after revocation.
	auto cached = app::random_uuid();
	w.sessions->put_session(cached, user_b, core::now_ms() + 60000, w.token_for(user_b));
	LAPILLI_CHECK(w.sessions->get_session(cached).has_value());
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
	LAPILLI_CHECK(w.redis.get("session:" + cached).has_value());
	Client resumed;
	resumed.connect(w.port, "/auth", "session, " + cached);
	LAPILLI_CHECK(resumed.read().at("type") == "guest_connected");
	LAPILLI_CHECK(!w.sessions->get_session(cached));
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

LAPILLI_TEST("guest: auth.mfa-verify promotes the connection; mfa-send-code and other actions") {
	auto& w = world();
	const app::MfaUser mu = app::load_mfa_user(w.db, user_g);
	const auto ticket = [&](const std::string& purpose) {
		return app::issue_mfa_ticket(w.redis, Json{{"userId", user_g}, {"snapshot", app::mfa_snapshot(mu)}, {"purpose", purpose},
		                                           {"binding", nullptr}, {"projectKey", nullptr}, {"mfaRevision", mu.mfa_revision},
		                                           {"onsite", nullptr}});
	};
	Client g;
	g.connect(w.port, "/auth");
	const std::string guest_sid = g.read()["session_id"].get<std::string>();
	const auto auth = [&g](const std::string& action, Json payload) {
		Json m{{"type", "module_request"}, {"module", "auth"}, {"action", action}};
		if (!payload.is_null()) m["payload"] = std::move(payload);
		g.send(m);
		return g.read();
	};
	LAPILLI_CHECK_EQ(auth("mfa-verify", nullptr)["message"].get<std::string>(), std::string("Payload required"));
	LAPILLI_CHECK_EQ(auth("login", Json::object())["message"].get<std::string>(),
	                 std::string("This sign-in method has been retired. Sign in with a passkey. (password)"));
	LAPILLI_CHECK_EQ(auth("refresh", Json::object())["message"].get<std::string>(),
	                 std::string("Guest auth action 'refresh' not supported. Use 'register' or 'login'."));
	LAPILLI_CHECK_EQ(auth("mfa-send-code", Json{{"mfaToken", "x"}, {"extra", 1}})["message"].get<std::string>(), std::string("Invalid MFA request"));
	LAPILLI_CHECK_EQ(auth("mfa-send-code", Json{{"mfaToken", ticket("guest")}})["message"].get<std::string>(), std::string("MFA method is required"));
	// REST 用の券はゲストでは使えない。
	Json r = auth("mfa-verify", Json{{"mfaToken", ticket("rest")}, {"method", "totp"}, {"code", "000000"}});
	LAPILLI_CHECK_EQ(r["code"].get<std::string>(), std::string("auth_error"));
	LAPILLI_CHECK_EQ(r["message"].get<std::string>(), std::string("MFA challenge does not match this operation"));
	// 正しいコードで昇格: 新しいセッション、トークン対、同じ接続で認証済みの操作ができる。
	const std::int64_t step = core::now_ms() / 1000 / 30;
	r = auth("mfa-verify", Json{{"mfaToken", ticket("guest")}, {"method", "totp"}, {"code", app::totp_code_at(totp_secret, step)}});
	LAPILLI_CHECK_EQ(r["type"].get<std::string>(), std::string("authenticated"));
	const std::string sid = r["session_id"].get<std::string>();
	LAPILLI_CHECK(sid != guest_sid && sid.rfind("guest_", 0) != 0);
	LAPILLI_CHECK(r["user_state"]["userId"] == user_g);
	LAPILLI_CHECK(r["user_state"]["state"] == "logged_in");
	LAPILLI_CHECK(r["refresh_token"].is_string());
	const auto claims = core::jwt::verify_hs256(r["access_token"].get<std::string>(), w.config.jwt_secret, core::now_ms() / 1000);
	LAPILLI_CHECK(claims["sub"] == user_g);
	LAPILLI_CHECK(w.redis.get("session:" + sid).has_value());
	g.send(Json{{"type", "module_request"}, {"module", "profile"}, {"action", "get"}});
	Json reply;
	for (int i = 0; i < 5; ++i) {
		reply = g.read();
		if (reply["type"] != "ping") break;
	}
	LAPILLI_CHECK_EQ(reply["type"].get<std::string>(), std::string("module_response"));
	// 昇格したので relay も使える (自分だけ宛てなので届く先は無いが、拒まれない)。
	LAPILLI_CHECK(w.registry.is_online(user_g));
	// 昇格した接続のセッションでも再接続できる。
	Client again;
	again.connect(w.port, "/auth", "session, " + sid);
	LAPILLI_CHECK_EQ(again.read()["type"].get<std::string>(), std::string("connected"));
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
	// 2 本を保持したまま 3 本目を検査。事前確認用の接続が枠を占有する競合を避ける。
	Client second;
	second.connect(w.port, "/auth");
	LAPILLI_CHECK(second.read().at("type") == "guest_connected");
	LAPILLI_CHECK_EQ(upgrade_status(w.port, "/auth"), -1);
	LAPILLI_CHECK_EQ(upgrade_status(w.port, "/ws/unknown"), -1);
	second.ws.close(websocket::close_code::normal);
	g.ws.close(websocket::close_code::normal);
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

LAPILLI_TEST("profile: update creates then patches, type checks, privacy, public view, optouts, unknown action") {
	auto& w = world();
	Client c;
	c.connect(w.port, "/auth?token=" + w.live_token(user_d));
	c.read();
	Json r = request(c, "profile", "update", Json{{"roleTitle", "Engineer"}, {"expertise", Json::array({"c++"})}});
	LAPILLI_CHECK_EQ(r["payload"]["roleTitle"].get<std::string>(), std::string("Engineer"));
	LAPILLI_CHECK_EQ(r["payload"]["bio"].get<std::string>(), std::string(""));
	LAPILLI_CHECK(r["payload"]["expertise"] == Json::array({"c++"}));
	LAPILLI_CHECK(r["payload"]["privacy"]["bio"] == true);
	r = request(c, "profile", "update", Json{{"bio", "hello"}});
	LAPILLI_CHECK_EQ(r["payload"]["roleTitle"].get<std::string>(), std::string("Engineer"));
	LAPILLI_CHECK_EQ(r["payload"]["bio"].get<std::string>(), std::string("hello"));
	LAPILLI_CHECK_EQ(error_of(request(c, "profile", "update", Json{{"bio", 5}})), std::string("roleTitle and bio must be strings"));
	LAPILLI_CHECK_EQ(error_of(request(c, "profile", "update", Json{{"hobbies", Json::array({1})}})),
	                 std::string("expertise and hobbies must be arrays of strings"));
	LAPILLI_CHECK_EQ(error_of(request(c, "profile", "update_privacy", Json{{"privacy", "x"}})), std::string("privacy object is required"));
	r = request(c, "profile", "update_privacy", Json{{"privacy", Json{{"bio", false}, {"roleTitle", true}, {"expertise", true}, {"hobbies", false}}}});
	LAPILLI_CHECK(r["payload"]["ok"] == true);

	// 他人 (user_b) から見た公開プロフィール: 隠した項目はキーごと無い。
	Client b;
	b.connect(w.port, "/auth?token=" + w.live_token(user_b));
	b.read();
	r = request(b, "user", "get_profile", Json{{"userId", user_d}});
	LAPILLI_CHECK_EQ(r["payload"]["displayName"].get<std::string>(), std::string("dave"));
	LAPILLI_CHECK_EQ(r["payload"]["roleTitle"].get<std::string>(), std::string("Engineer"));
	LAPILLI_CHECK(!r["payload"].contains("bio"));
	LAPILLI_CHECK(!r["payload"].contains("hobbies"));
	// プロフィールの無い人は既定 (全部公開・空)。
	r = request(b, "user", "get_profile", Json{{"userId", user_c}});
	LAPILLI_CHECK_EQ(r["payload"]["bio"].get<std::string>(), std::string(""));
	LAPILLI_CHECK(r["payload"]["hobbies"] == Json::array());
	LAPILLI_CHECK_EQ(error_of(request(b, "user", "get_profile", Json{{"userId", "nope"}})), std::string("User not found"));

	// オプトアウト: core/personality はプロフィールの中身も消す。
	r = request(c, "profile", "optout", Json{{"serviceId", "core"}, {"categoryKey", "personality"}});
	LAPILLI_CHECK(r["payload"]["ok"] == true);
	request(c, "profile", "optout", Json{{"serviceId", "core"}, {"categoryKey", "personality"}}); // 2 回目も ok
	r = request(c, "profile", "list_optouts");
	LAPILLI_CHECK_EQ(r["payload"].size(), std::size_t(1));
	LAPILLI_CHECK_EQ(r["payload"][0]["serviceId"].get<std::string>(), std::string("core"));
	LAPILLI_CHECK(r["payload"][0]["optedOutAt"].get<std::string>().size() == 24);
	r = request(c, "profile", "get");
	LAPILLI_CHECK_EQ(r["payload"]["roleTitle"].get<std::string>(), std::string(""));
	LAPILLI_CHECK(r["payload"]["expertise"] == Json::array());
	LAPILLI_CHECK(r["payload"]["privacy"]["bio"] == false); // privacy は残る
	request(c, "profile", "remove_optout", Json{{"serviceId", "core"}, {"categoryKey", "personality"}});
	LAPILLI_CHECK(request(c, "profile", "list_optouts")["payload"] == Json::array());
	LAPILLI_CHECK_EQ(error_of(request(c, "profile", "optout", Json{{"serviceId", "core"}})), std::string("categoryKey is required"));
	LAPILLI_CHECK_EQ(error_of(request(c, "profile", "zzz")), std::string("Unknown profile action: zzz"));
}

LAPILLI_TEST("user: get shows email and role only to self and admins; search escapes wildcards") {
	auto& w = world();
	Client b, root;
	b.connect(w.port, "/auth?token=" + w.live_token(user_b));
	b.read();
	root.connect(w.port, "/auth?token=" + w.live_token(user_admin, "admin"));
	root.read();
	Json r = request(b, "user", "get", Json{{"userId", user_b}});
	LAPILLI_CHECK_EQ(r["payload"]["email"].get<std::string>(), std::string("bob@example.test"));
	LAPILLI_CHECK_EQ(r["payload"]["role"].get<std::string>(), std::string("general"));
	LAPILLI_CHECK(r["payload"]["avatarUrl"].is_null());
	r = request(b, "user", "get", Json{{"userId", user_admin}});
	LAPILLI_CHECK_EQ(r["payload"]["login"].get<std::string>(), std::string("root"));
	LAPILLI_CHECK(!r["payload"].contains("email"));
	LAPILLI_CHECK(!r["payload"].contains("role"));
	r = request(root, "user", "get", Json{{"userId", user_b}});
	LAPILLI_CHECK_EQ(r["payload"]["email"].get<std::string>(), std::string("bob@example.test"));
	// 連携している user_f の role は主 (user_a) の role。
	r = request(root, "user", "get", Json{{"userId", user_f}});
	LAPILLI_CHECK_EQ(r["payload"]["role"].get<std::string>(), std::string("general"));
	LAPILLI_CHECK_EQ(error_of(request(b, "user", "get", Json{{"userId", "eeeeeeee-0000-4000-8000-0000000000ff"}})), std::string("User not found"));
	LAPILLI_CHECK_EQ(error_of(request(b, "user", "get", Json::object())), std::string("userId is required"));

	r = request(b, "user", "search", Json{{"query", "bo"}});
	LAPILLI_CHECK_EQ(r["payload"].size(), std::size_t(1));
	LAPILLI_CHECK_EQ(r["payload"][0]["id"].get<std::string>(), user_b);
	LAPILLI_CHECK(!r["payload"][0].contains("email"));
	LAPILLI_CHECK(request(b, "user", "search", Json{{"query", "%%"}})["payload"] == Json::array());
	LAPILLI_CHECK(request(b, "user", "search", Json{{"query", "example.test"}})["payload"] == Json::array());
	r = request(root, "user", "search", Json{{"query", "example.test"}});
	LAPILLI_CHECK_EQ(r["payload"].size(), std::size_t(2));
	LAPILLI_CHECK(r["payload"][0].contains("email"));
	LAPILLI_CHECK_EQ(error_of(request(b, "user", "search", Json{{"query", "b"}})), std::string("Query must be at least 2 characters"));

	LAPILLI_CHECK(request(b, "user", "test_account_deletion")["payload"]["enabled"] == false);
	LAPILLI_CHECK(error_of(request(b, "user", "delete_account")) == "Action authentication required");
	LAPILLI_CHECK_EQ(error_of(request(b, "user", "zzz")), std::string("Unknown user action: zzz"));
}

LAPILLI_TEST("user_access: pending user applies and withdraws; admins list requests") {
	auto& w = world();
	Client p, b, root;
	p.connect(w.port, "/auth?token=" + w.live_token(user_pending));
	p.read();
	b.connect(w.port, "/auth?token=" + w.live_token(user_b));
	b.read();
	root.connect(w.port, "/auth?token=" + w.live_token(user_admin, "admin"));
	root.read();

	Json r = request(p, "user_access", "status");
	LAPILLI_CHECK_EQ(r["payload"]["status"].get<std::string>(), std::string("pending"));
	LAPILLI_CHECK(r["payload"]["request"].is_null());
	// 許可待ちでは本人用以外は断られる。
	LAPILLI_CHECK_EQ(error_of(request(p, "user", "search", Json{{"query", "bo"}})),
	                 std::string("This account is waiting for approval. Request access from Cernere."));
	LAPILLI_CHECK_EQ(error_of(request(p, "user_access", "apply", Json{{"purpose", "   "}})),
	                 std::string("Describe how you will use Cernere (1-500 characters)"));
	LAPILLI_CHECK_EQ(error_of(request(p, "user_access", "apply", Json{{"purpose", "x"}, {"more", 1}})), std::string("purpose is required"));
	r = request(p, "user_access", "apply", Json{{"purpose", "  study  "}});
	const std::string request_id = r["payload"]["requestId"].get<std::string>();
	LAPILLI_CHECK_EQ(error_of(request(p, "user_access", "apply", Json{{"purpose", "again"}})), std::string("A request is already waiting for review"));
	r = request(p, "user_access", "status");
	LAPILLI_CHECK_EQ(r["payload"]["request"]["id"].get<std::string>(), request_id);
	LAPILLI_CHECK_EQ(r["payload"]["request"]["purpose"].get<std::string>(), std::string("study"));
	LAPILLI_CHECK_EQ(r["payload"]["request"]["state"].get<std::string>(), std::string("open"));

	LAPILLI_CHECK_EQ(error_of(request(b, "user_access", "list", nullptr)), std::string("An active administrator is required"));
	LAPILLI_CHECK_EQ(error_of(request(b, "user_access", "apply", Json{{"purpose", "x"}})), std::string("Only accounts waiting for approval can apply"));
	r = request(root, "user_access", "list", nullptr);
	LAPILLI_CHECK_EQ(r["payload"]["items"].size(), std::size_t(1));
	const Json item = r["payload"]["items"][0];
	LAPILLI_CHECK_EQ(item["userId"].get<std::string>(), user_pending);
	LAPILLI_CHECK_EQ(item["status"].get<std::string>(), std::string("pending"));
	LAPILLI_CHECK(item["revision"] == 0);
	LAPILLI_CHECK(item["registrationOrigin"].is_null());
	LAPILLI_CHECK(item["exception"] == false);
	LAPILLI_CHECK(item["vob"].is_null());
	LAPILLI_CHECK_EQ(item["request"]["purpose"].get<std::string>(), std::string("study"));
	r = request(root, "user_access", "list", Json{{"status", "active"}});
	LAPILLI_CHECK(r["payload"]["items"].size() >= 6);
	LAPILLI_CHECK_EQ(error_of(request(root, "user_access", "list", Json::object())),
	                 std::string("status must be requests, pending, active or locked"));
	LAPILLI_CHECK(error_of(request(root, "user_access", "decide", Json{{"userId", user_pending}})) == "Action authentication required");
	LAPILLI_CHECK_EQ(error_of(request(root, "user_access", "zzz")), std::string("Unknown user_access action"));

	LAPILLI_CHECK(request(p, "user_access", "withdraw")["payload"]["withdrawn"] == true);
	LAPILLI_CHECK(request(p, "user_access", "withdraw")["payload"]["withdrawn"] == false);
	LAPILLI_CHECK(request(root, "user_access", "list", nullptr)["payload"]["items"] == Json::array());
}

LAPILLI_TEST("user_access.decide: proof, approval, lock, revision, session close and outbox") {
	auto &w = world();
	const std::string org = "44444444-0000-4000-8000-000000000008";
	const auto target = app::random_uuid();
	w.db.query("INSERT INTO organizations(id,name,slug,created_by) VALUES($1,'Live access','org-live-access',$2)",
	           {org, user_admin});
	w.db.query("INSERT INTO users(id,login,display_name,role,access_status,registration_origin,registration_place_id) "
	           "VALUES($1,'new-access','Applicant','general','pending','discord_vob',$2)",
	           {target, org});
	Client applicant, root, nonadmin;
	applicant.connect(w.port, "/auth?token=" + w.live_token(target));
	applicant.read();
	root.connect(w.port, "/auth?token=" + w.live_token(user_admin, "admin"));
	auto sid = root.read().at("session_id").get<std::string>();
	nonadmin.connect(w.port, "/auth?token=" + w.live_token(user_b));
	auto sid_b = nonadmin.read().at("session_id").get<std::string>();
	auto apply = request(applicant, "user_access", "apply", Json{{"purpose", "test"}});
	LAPILLI_CHECK(apply.at("payload").contains("requestId"));
	auto decide = [&](const std::string &choice, int revision, const std::string &id, bool admin = true) {
		auto proof = app::issue_action_proof(
		    w.redis, {admin ? user_admin : user_b, "ws:" + (admin ? sid : sid_b), "user_access.decide", id});
		return request(
		    admin ? root : nonadmin, "user_access", "decide",
		    Json{{"userId", id}, {"decision", choice}, {"expectedRevision", revision}, {"reasonCode", " review "}},
		    proof.at("proof").get<std::string>());
	};
	LAPILLI_CHECK(error_of(decide("approve", 0, target, false)) == "An active administrator is required");
	LAPILLI_CHECK(error_of(decide("lock", 0, user_admin)) == "You cannot decide your own access");
	LAPILLI_CHECK(error_of(decide("approve", 1, target)) ==
	              "This account changed since you loaded it; reload and try again");
	LAPILLI_CHECK(decide("approve", 0, target)["payload"]["revision"] == 1);
	LAPILLI_CHECK(read_until_closed(applicant) == 1008);
	LAPILLI_CHECK(
	    !w.db.query("SELECT 1 FROM organization_members WHERE organization_id=$1 AND user_id=$2 AND role='member'",
	                {org, target})
	         .empty());
	LAPILLI_CHECK(
	    !w.db.query("SELECT 1 FROM registration_requests WHERE user_id=$1 AND state='approved'", {target}).empty());
	w.db.query("INSERT INTO device_pairings(id,user_id,token_digest,auth_epoch,expires_at) "
	           "VALUES(gen_random_uuid(),$1,'test-digest',1,now()+interval '1 day')",
	           {target});
	LAPILLI_CHECK(error_of(decide("reject", 1, target)) == "Cannot reject an account that is active");
	LAPILLI_CHECK(decide("lock", 1, target)["payload"]["status"] == "locked");
	LAPILLI_CHECK(
	    !w.db.query("SELECT 1 FROM device_pairings WHERE user_id=$1 AND revoked_at IS NOT NULL", {target}).empty());
	LAPILLI_CHECK(decide("unlock", 2, target)["payload"]["status"] == "active");
	LAPILLI_CHECK(
	    w.db.query("SELECT 1 FROM access_decisions WHERE target_user_id=$1 AND reason_code='review'", {target})
	        .size() == 3);
	LAPILLI_CHECK(
	    !w.db.query("SELECT 1 FROM users WHERE id=$1 AND auth_epoch=3 AND access_revision=3", {target}).empty());
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM notification_outbox n JOIN security_events e ON e.id=n.event_id WHERE "
	                         "e.user_id=$1 AND n.channel='relay'",
	                         {target})
	                  .size() == 3);
}

LAPILLI_TEST("security_event.list and device_session.list") {
	auto& w = world();
	w.db.query("INSERT INTO security_events (id, user_id, kind, severity, detail, created_at) VALUES "
	           "('11111111-0000-4000-8000-000000000001', $1, 'login.new_device', 'normal', '{\"ip\":\"x\"}', now() - interval '1 hour'), "
	           "('11111111-0000-4000-8000-000000000002', $1, 'access.approved', 'high', '{}', now())",
	           {user_c});
	w.db.query("INSERT INTO device_credentials (id, user_id, client_kind, token_key_id, current_secret_hash, expires_at) VALUES "
	           "('22222222-0000-4000-8000-000000000001', $1, 'browser', 'k1', 'h', now() + interval '1 day'), "
	           "('22222222-0000-4000-8000-000000000002', $1, 'native', 'k1', 'h', now() - interval '1 day')",
	           {user_c});
	Client c;
	c.connect(w.port, "/auth?token=" + w.live_token(user_c));
	c.read();
	Json r = request(c, "security_event", "list");
	LAPILLI_CHECK_EQ(r["payload"]["events"].size(), std::size_t(2));
	LAPILLI_CHECK_EQ(r["payload"]["events"][0]["kind"].get<std::string>(), std::string("access.approved"));
	LAPILLI_CHECK_EQ(r["payload"]["events"][1]["detail"]["ip"].get<std::string>(), std::string("x"));
	LAPILLI_CHECK_EQ(error_of(request(c, "security_event", "zzz")), std::string("Unknown security_event action"));

	r = request(c, "device_session", "list");
	LAPILLI_CHECK(r["payload"]["enabled"] == false);
	LAPILLI_CHECK(!r["payload"].contains("currentDeviceId"));
	LAPILLI_CHECK_EQ(r["payload"]["devices"].size(), std::size_t(1)); // 期限切れは出ない
	LAPILLI_CHECK_EQ(r["payload"]["devices"][0]["clientKind"].get<std::string>(), std::string("browser"));
	LAPILLI_CHECK(error_of(request(c, "device_session", "revoke_all")) == "Action authentication required");
	LAPILLI_CHECK_EQ(error_of(request(c, "device_session", "zzz")), std::string("Unknown device session action"));
}

LAPILLI_TEST("project_definition and org_project: admin writes, member visibility, manager enable") {
	auto& w = world();
	const std::string org = "44444444-0000-4000-8000-000000000001";
	w.db.query("INSERT INTO organizations (id, name, slug, created_by) VALUES ($1, 'Org', 'org-live', $2)", {org, user_admin});
	w.db.query("INSERT INTO organization_members (organization_id, user_id, role) VALUES ($1, $2, 'leader'), ($1, $3, 'member')",
	           {org, user_c, user_d});
	Client root, c, d, b;
	root.connect(w.port, "/auth?token=" + w.live_token(user_admin, "admin"));
	const auto root_sid = root.read().at("session_id").get<std::string>();
	c.connect(w.port, "/auth?token=" + w.live_token(user_c));
	const auto sid = c.read().at("session_id").get<std::string>();
	d.connect(w.port, "/auth?token=" + w.live_token(user_d));
	d.read();
	b.connect(w.port, "/auth?token=" + w.live_token(user_b));
	b.read();

	LAPILLI_CHECK_EQ(error_of(request(c, "project_definition", "create", Json{{"code", "ars"}, {"name", "Ars"}})), std::string("System admin required"));
	LAPILLI_CHECK_EQ(error_of(request(root, "project_definition", "create", Json{{"code", "ars-live"}})), std::string("name is required"));
	Json r = request(root, "project_definition", "create", Json{{"code", "ars-live"}, {"name", "Ars"}, {"commands", Json::array({"x"})}});
	const std::string def = r["payload"]["id"].get<std::string>();
	LAPILLI_CHECK_EQ(error_of(request(root, "project_definition", "create", Json{{"code", "ars-live"}, {"name", "Again"}})),
	                 std::string("Project definition code already exists"));
	r = request(c, "project_definition", "get", Json{{"id", def}});
	LAPILLI_CHECK_EQ(r["payload"]["code"].get<std::string>(), std::string("ars-live"));
	LAPILLI_CHECK(r["payload"]["dataSchema"] == Json::object());
	LAPILLI_CHECK(r["payload"]["commands"] == Json::array({"x"}));
	LAPILLI_CHECK_EQ(r["payload"]["pluginRepository"].get<std::string>(), std::string(""));
	request(root, "project_definition", "update", Json{{"id", def}, {"name", "Ars 2"}, {"pluginRepository", "https://example.test/p"}});
	request(root, "project_definition", "update", Json{{"id", def}, {"name", "Ars 3"}}); // pluginRepository は残る
	r = request(c, "project_definition", "get", Json{{"id", def}});
	LAPILLI_CHECK_EQ(r["payload"]["name"].get<std::string>(), std::string("Ars 3"));
	LAPILLI_CHECK_EQ(r["payload"]["pluginRepository"].get<std::string>(), std::string("https://example.test/p"));
	LAPILLI_CHECK(r["payload"]["commands"] == Json::array()); // commands 未指定は [] で上書き (Node 版と同じ)
	bool listed = false;
	const Json all = request(b, "project_definition", "list");
	for (const auto& item : all["payload"]) listed = listed || item["id"] == def;
	LAPILLI_CHECK(listed);
	LAPILLI_CHECK_EQ(error_of(request(b, "project_definition", "get", Json{{"id", "x"}})), std::string("Project definition not found"));
	LAPILLI_CHECK(error_of(request(root, "project_definition", "delete", Json{{"id", def}})) == "Action authentication required");
	LAPILLI_CHECK_EQ(error_of(request(root, "project_definition", "zzz")), std::string("Unknown project_definition action: zzz"));

	// org_project: member は見られるが有効化できない。leader は有効化できる。非メンバーには組織が無いのと同じ 404。
	LAPILLI_CHECK_EQ(error_of(request(d, "org_project", "enable", Json{{"organizationId", org}, {"projectDefinitionId", def}})),
	                 std::string("Insufficient organization permissions"));
	LAPILLI_CHECK(request(c, "org_project", "enable", Json{{"organizationId", org}, {"projectDefinitionId", def}})["payload"]["ok"] == true);
	LAPILLI_CHECK_EQ(error_of(request(c, "org_project", "enable", Json{{"organizationId", org}, {"projectDefinitionId", def}})),
	                 std::string("Project is already enabled for this organization"));
	LAPILLI_CHECK_EQ(error_of(request(c, "org_project", "enable", Json{{"organizationId", org}, {"projectDefinitionId", "44444444-0000-4000-8000-0000000000ff"}})),
	                 std::string("Organization or project definition not found"));
	r = request(d, "org_project", "list", Json{{"organizationId", org}});
	LAPILLI_CHECK_EQ(r["payload"].size(), std::size_t(1));
	LAPILLI_CHECK_EQ(r["payload"][0]["name"].get<std::string>(), std::string("Ars 3"));
	LAPILLI_CHECK_EQ(request(root, "org_project", "list", Json{{"organizationId", org}})["payload"].size(), std::size_t(1));
	LAPILLI_CHECK_EQ(error_of(request(b, "org_project", "list", Json{{"organizationId", org}})), std::string("Organization not found"));
	LAPILLI_CHECK_EQ(error_of(request(b, "org_project", "list", Json{{"organizationId", "nope"}})), std::string("Organization not found"));
	const Json target{{"organizationId", org}, {"projectDefinitionId", def}};
	LAPILLI_CHECK(error_of(request(c, "org_project", "disable", target)) == "Action authentication required");
	const auto disable = app::issue_action_proof(w.redis, {user_c, "ws:" + sid, "org_project.disable", org + ":" + def})
	                         .at("proof")
	                         .get<std::string>();
	LAPILLI_CHECK(request(c, "org_project", "disable", target, disable)["payload"]["ok"] == true);
	LAPILLI_CHECK(error_of(request(c, "org_project", "disable", target, disable)) ==
	              "Action proof is missing, expired, or already used");
	LAPILLI_CHECK(request(c, "org_project", "list", Json{{"organizationId", org}})["payload"].empty());
	auto erase = [&](Client &client, const std::string &user, const std::string &session, const std::string &resource) {
		auto proof = app::issue_action_proof(w.redis, {user, "ws:" + session, "project_definition.delete", resource});
		return request(client, "project_definition", "delete", Json{{"id", def}}, proof.at("proof").get<std::string>());
	};
	LAPILLI_CHECK(error_of(erase(c, user_c, sid, def)) == "System admin required");
	LAPILLI_CHECK(error_of(erase(root, user_admin, root_sid, org)) == "Action proof does not match this operation");
	LAPILLI_CHECK(erase(root, user_admin, root_sid, def)["payload"]["ok"] == true);
	LAPILLI_CHECK(error_of(request(root, "project_definition", "get", Json{{"id", def}})) ==
	              "Project definition not found");
}

LAPILLI_TEST("consent WS: bound proof, opt-out backup, update and revoke") {
	auto &w = world();
	w.db.query(R"(INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition)
	 VALUES ('ws-consent','ws_consent','Consent','ws-consent-client','x',
	 '{"profile_access":{"read":["bio"]},"user_data":{"columns":{"nick":{"module":"home"}}}}'))");
	w.db.query("CREATE TABLE project_data_ws_consent(user_id uuid PRIMARY KEY, nick text, _deleted_columns jsonb, "
	           "updated_at timestamptz)");
	w.db.query("INSERT INTO project_data_ws_consent VALUES($1,'Ada','{}',now())", {user_c});
	Client c;
	c.connect(w.port, "/auth?token=" + w.live_token(user_d));
	auto sid = c.read().at("session_id").get<std::string>();
	Json p{{"subjectKind", "project"}, {"subjectKey", "ws-consent"}};
	auto run = [&](const std::string &action, const Json &payload) {
		auto proof = app::issue_action_proof(w.redis, {user_d, "ws:" + sid, "consent." + action, "project:ws-consent"});
		return request(c, "consent", action, payload, proof.at("proof").get<std::string>());
	};
	LAPILLI_CHECK(request(c, "consent", "get", p)["payload"]["satisfied"] == false);
	LAPILLI_CHECK(error_of(request(c, "consent", "decide", p)) == "Action authentication required");
	auto grant = p;
	grant["recommended"] = Json::array({"profile.bio", "profile.email"});
	auto r = run("decide", grant);
	LAPILLI_CHECK(r["payload"]["satisfied"] == true);
	LAPILLI_CHECK(!w.db.query("SELECT 1 FROM project_data_ws_consent WHERE user_id=$1 AND nick IS NULL AND "
	                          "_deleted_columns->>'nick'='Ada'",
	                          {user_c})
	                   .empty());
	LAPILLI_CHECK(!w.db.query("SELECT 1 FROM user_service_consents WHERE subject_key='ws-consent' AND "
	                          "granted='[\"identity.basic\",\"profile.bio\"]'")
	                   .empty());
	grant["recommended"] = Json::array({"user_data.module:home"});
	LAPILLI_CHECK(run("decide", grant)["payload"]["satisfied"] == true);
	LAPILLI_CHECK(!request(c, "consent", "list")["payload"].empty());
	LAPILLI_CHECK(run("revoke", p)["payload"]["satisfied"] == false);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM consent_decisions WHERE subject_key='ws-consent'").size() == 3);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM user_data_optouts WHERE service_id='ws-consent'").size() == 2);
}

LAPILLI_TEST("/auth managed_project: own data, federation subject, optout and no restoration") {
	auto &w = world();
	w.db.query(R"(INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition)
 VALUES ('ws-personal','ws_personal','Test','ws-personal-client','x',
 '{"user_data":{"columns":{"nick":{"module":"home"},"retired":{"module":"home","_deleted":true}}}}'))");
	w.db.query("CREATE TABLE project_data_ws_personal(user_id uuid PRIMARY KEY, nick text, retired text, "
	           "_deleted_columns jsonb, updated_at timestamptz)");
	w.db.query(
	    "INSERT INTO project_data_ws_personal VALUES($1,'Ada','private','{}',now()),($2,'Other','private','{}',now())",
	    {user_c, user_b});
	w.db.query("INSERT INTO project_oauth_tokens(id,project_key,user_id,provider) "
	           "VALUES(gen_random_uuid(),'ws-personal',$1,'test')",
	           {user_c});
	auto cache = "project_data:" + user_c + ":ws-personal";
	w.redis.set_ex(cache, "{}", 60);
	Client c;
	c.connect(w.port, "/auth?token=" + w.live_token(user_d));
	c.read();
	auto run = [&](const std::string &op) {
		return request(c, "managed_project", op, Json{{"projectKey", "ws-personal"}, {"moduleKey", "home"}})
		    .at("payload");
	};
	auto current = run("my_data");
	LAPILLI_CHECK(current.at("data").size() == 1 && current.at("data").at("nick") == "Ada");
	LAPILLI_CHECK(run("my_data_all").dump().find("ws-personal") != std::string::npos);
	bool seen = false;
	auto overview = run("overview");
	for (auto &v : overview)
		if (v.at("key") == "ws-personal")
			seen = v.at("inUse") == true && v.at("filledColumns") == 1 && v.at("totalColumns") == 1;
	LAPILLI_CHECK(seen);
	LAPILLI_CHECK(run("optout").at("deletedColumns") == Json::array({"nick"}));
	LAPILLI_CHECK(run("list_optouts").at(0).at("userId") == user_c && !w.redis.get(cache));
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM project_oauth_tokens WHERE project_key='ws-personal'").empty());
	LAPILLI_CHECK(!w.db.query("SELECT 1 FROM project_data_ws_personal WHERE user_id=$1 AND nick IS NULL AND "
	                          "_deleted_columns->>'nick'='Ada'",
	                          {user_c})
	                   .empty());
	LAPILLI_CHECK(run("remove_optout").at("message") == "Opt-out removed" && run("list_optouts").empty());
	LAPILLI_CHECK(run("my_data").at("data").at("nick").is_null());
	LAPILLI_CHECK(
	    !w.db.query("SELECT 1 FROM project_data_ws_personal WHERE user_id=$1 AND nick='Other'", {user_b}).empty());
}

LAPILLI_TEST("/ws/project: token checks, connected, request_id, verify_token, errors, ping") {
	auto& w = world();
	LAPILLI_CHECK_EQ(handshake_status(w.port, "/ws/project"), 401);
	LAPILLI_CHECK_EQ(handshake_status(w.port, "/ws/project?token=" + w.project_token("proj-ws", "livews-proj", 1)), 401); // 古い世代
	LAPILLI_CHECK_EQ(handshake_status(w.port, "/ws/project?token=" + w.project_token("proj-ws", "other", 2)), 401);
	LAPILLI_CHECK_EQ(handshake_status(w.port, "/ws/project?token=" + w.live_token(user_b)), 401); // 利用者トークン
	const std::string token = w.project_token("proj-ws", "livews-proj", 2);
	Client p;
	p.connect(w.port, "/ws/project", "bearer, " + token);
	LAPILLI_CHECK_EQ(p.accepted_protocol, std::string("bearer"));
	const Json hello = p.read();
	LAPILLI_CHECK_EQ(hello["type"].get<std::string>(), std::string("connected"));
	LAPILLI_CHECK_EQ(hello["project_key"].get<std::string>(), std::string("livews-proj"));
	LAPILLI_CHECK_EQ(hello["client_id"].get<std::string>(), std::string("proj-ws"));
	LAPILLI_CHECK(hello["connection_id"].get<std::string>().rfind("proj_", 0) == 0);
	LAPILLI_CHECK_EQ(p.read()["type"].get<std::string>(), std::string("ping"));

	LAPILLI_CHECK(app::primary_user_id_for_subject(w.db, user_c) == user_d);
	LAPILLI_CHECK(app::primary_user_id_for_subject(w.db, user_b) == user_b);
	const auto permissions = [&](const std::string& target) {
		p.send(Json{{"type", "module_request"}, {"module", "managed_project"}, {"action", "get_user_permissions"},
		            {"payload", Json{{"userId", user_a}, {"targetProjectKey", target}}}});
		return p.read_skip_ping();
	};
	LAPILLI_CHECK(permissions("other").at("message") == "Cross-project permission access is not allowed");
	LAPILLI_CHECK(permissions("livews-proj").at("payload").at("permissions").at(1).at("state") == "undecided");
	w.db.query("INSERT INTO user_service_consents(user_id,subject_kind,subject_key,declaration_version,granted,denied) "
	           "VALUES ($1,'project','livews-proj',1,'[\"identity.basic\",\"user_data.module:core\"]','[]')", {user_a});
	LAPILLI_CHECK(permissions("livews-proj").at("payload").at("permissions").at(1).at("state") == "granted");
	w.db.query("INSERT INTO user_data_optouts(user_id,service_id,category_key) VALUES ($1,'livews-proj','module:core')", {user_a});
	auto denied = permissions("livews-proj").at("payload");
	LAPILLI_CHECK(denied.at("permissions").at(1).at("state") == "denied");
	LAPILLI_CHECK(denied.at("optedOutModules") == Json::array({"core"}));
	w.db.query("UPDATE user_service_consents SET revoked_at=now() WHERE user_id=$1 AND subject_key='livews-proj'", {user_a});
	LAPILLI_CHECK(permissions("livews-proj").at("payload").at("permissions").at(0).at("allowed") == false);

	p.send(Json{{"type", "module_request"}, {"request_id", "r1"}, {"module", "managed_project"}, {"action", "verify_token"},
	            {"payload", Json{{"token", token}}}});
	Json r = p.read_skip_ping();
	LAPILLI_CHECK_EQ(r["type"].get<std::string>(), std::string("module_response"));
	LAPILLI_CHECK_EQ(r["request_id"].get<std::string>(), std::string("r1"));
	LAPILLI_CHECK(r["payload"]["valid"] == true);
	LAPILLI_CHECK_EQ(r["payload"]["projectKey"].get<std::string>(), std::string("livews-proj"));
	LAPILLI_CHECK(r["payload"]["exp"].is_number_integer());
	p.send(Json{{"type", "module_request"}, {"module", "managed_project"}, {"action", "verify_token"}, {"payload", Json{{"token", "x.y.z"}}}});
	r = p.read_skip_ping();
	LAPILLI_CHECK(!r.contains("request_id"));
	LAPILLI_CHECK((r["payload"] == Json{{"valid", false}}));
	p.send(Json{{"type", "module_request"}, {"request_id", 7}, {"module", "managed_project"}, {"action", "verify_token"}});
	r = p.read_skip_ping();
	LAPILLI_CHECK_EQ(r["type"].get<std::string>(), std::string("error"));
	LAPILLI_CHECK(r["request_id"] == 7);
	LAPILLI_CHECK_EQ(r["code"].get<std::string>(), std::string("command_error"));
	LAPILLI_CHECK_EQ(r["message"].get<std::string>(), std::string("Missing or invalid field: token"));
	LAPILLI_CHECK_EQ(r["module"].get<std::string>(), std::string("managed_project"));
	p.send(Json{{"type", "module_request"}, {"module", "nope"}, {"action", "x"}});
	LAPILLI_CHECK_EQ(p.read_skip_ping()["message"].get<std::string>(), std::string("Unknown command: nope.x (project: livews-proj)"));
	p.send(Json{{"type", "module_request"}, {"module", "voluptas_survey"}, {"action", "get_response"}});
	LAPILLI_CHECK_EQ(p.read_skip_ping()["message"].get<std::string>(), std::string("Voluptas survey command failed"));
	LAPILLI_CHECK(request(p,"managed_project","update_schema",Json{{"key","other"}}).at("message")=="project key mismatch");
	p.ws.write(asio::buffer(std::string("{oops")));
	LAPILLI_CHECK_EQ(p.read_skip_ping()["code"].get<std::string>(), std::string("invalid_message"));
	// pong・形の合わないものは黙って捨てる: 次に返るのは後の要求への応答。
	p.send(Json{{"type", "pong"}, {"ts", 1}});
	p.send(Json{{"type", "module_request"}, {"module", "managed_project"}});
	p.send(Json{{"type", "module_request"}, {"request_id", "last"}, {"module", "managed_project"}, {"action", "verify_token"}, {"payload", Json{{"token", "t"}}}});
	LAPILLI_CHECK_EQ(p.read_skip_ping()["request_id"].get<std::string>(), std::string("last"));

	// 利用者の /auth から見る managed_project.list / get (接続数・frontendUrl・module ごとの列)。
	Client b;
	b.connect(w.port, "/auth?token=" + w.live_token(user_b));
	b.read();
	const Json list = request(b, "managed_project", "list");
	bool seen = false;
	for (const auto& item : list["payload"]) {
		if (item["key"] != "livews-proj") continue;
		seen = true;
		LAPILLI_CHECK(item["connectionCount"] == 1);
		LAPILLI_CHECK_EQ(item["frontendUrl"].get<std::string>(), std::string("https://app.example.test"));
		LAPILLI_CHECK(item["lastConnectedAt"].is_string());
		LAPILLI_CHECK(item["isActive"] == true);
	}
	LAPILLI_CHECK(seen);
	const Json launch{{"projectKey", "livews-proj"}};
	auto detail = request(b, "managed_project", "connections", launch).at("payload");
	LAPILLI_CHECK(detail.at("connectionCount") == 1 && detail.at("connections").at(0).at("clientId") == "proj-ws");
	LAPILLI_CHECK(detail.at("connections").at(0).size() == 3);
	LAPILLI_CHECK(error_of(request(b, "managed_project", "open_url", launch)) == "Invalid Composite destination");
	w.db.query(R"(UPDATE managed_projects SET schema_definition=schema_definition||
		'{"composite_origins":["https://app.example.test"]}' WHERE key='livews-proj')");
	auto target_url = request(b, "managed_project", "open_url", launch).at("payload");
	LAPILLI_CHECK(target_url.size() == 1 && target_url.at("url") == "https://app.example.test");
	r = request(b, "managed_project", "get", Json{{"key", "livews-proj"}});
	LAPILLI_CHECK_EQ(r["payload"]["clientId"].get<std::string>(), std::string("proj-ws"));
	LAPILLI_CHECK(r["payload"]["columnsByModule"]["core"] == Json::array({Json{{"name", "nick"}, {"type", "text"}}}));
	LAPILLI_CHECK(r["payload"]["columnsByModule"]["default"] == Json::array({Json{{"name", "score"}, {"type", "int"}, {"description", "pts"}}}));
	LAPILLI_CHECK_EQ(error_of(request(b, "managed_project", "get", Json{{"key", "none"}})), std::string("Project not found"));
	auto templates = request(b, "managed_project", "templates").at("payload");
	LAPILLI_CHECK(templates.size() == 5 && templates.at(0).at("key") == "bibliotheca");
	for (auto &meta : templates) {
		auto result = request(b, "managed_project", "get_template", Json{{"key", meta.at("key")}});
		LAPILLI_CHECK(result.at("payload").at("project") == meta);
	}
	auto fallback = request(b, "managed_project", "get_template", Json{{"key", "new-service"}});
	LAPILLI_CHECK(fallback.at("payload").at("project").at("key") == "my_service");
	LAPILLI_CHECK_EQ(error_of(request(b, "managed_project", "zzz")), std::string("Unknown managed_project action: zzz"));
}

LAPILLI_TEST("/ws/project: profile and identity claims use primary data, subject grants and denials") {
	auto& w = world();
	Client client;
	client.connect(w.port, "/ws/project", "bearer, " + w.project_token("proj-ws", "livews-proj", 2));
	(void)client.read();
	(void)client.read();
	auto rpc = [&](const std::string& module, const std::string& action, const Json& payload) {
		client.send(Json{{"type", "module_request"}, {"module", module}, {"action", action}, {"payload", payload}});
		return client.read_skip_ping();
	};
	w.db.query("CREATE TABLE project_data_livews_proj (user_id uuid PRIMARY KEY, created_at timestamptz DEFAULT now(), updated_at timestamptz DEFAULT now(), nick text,score integer,tags jsonb,end_at timestamptz)");
	w.db.query("INSERT INTO project_data_livews_proj(user_id) SELECT gen_random_uuid() FROM generate_series(1,101)");
	auto registrations = [&](const Json& cursor) { return rpc("managed_project", "list_registrations", cursor); };
	LAPILLI_CHECK(registrations(Json{{"targetProjectKey","other"}}).at("message") == "Invalid registration cursor");
	auto first = registrations(Json::object()).at("payload");
	LAPILLI_CHECK(first.at("registrations").size() == 100 && first.at("registrations").front().size() == 2);
	auto last = registrations(Json{{"after",first.at("next")}}).at("payload");
	LAPILLI_CHECK(last.at("registrations").size() == 1 && last.at("next").is_null());
	Json who{{"userId", user_c}};
	Json oauth{{"userId", user_c}, {"provider", "local-test"}};
	auto store = oauth;
	store["accessToken"] = app::random_uuid();
	store["refreshToken"] = app::random_uuid();
	store["expiresAt"] = "2030-01-02T03:04:05.000Z";
	LAPILLI_CHECK(rpc("managed_project", "store_oauth_token", store).at("payload").at("ok") == true);
	const auto cipher = [&] {
		return w.db.query("SELECT refresh_token FROM project_oauth_tokens WHERE project_key='livews-proj' AND user_id=$1 "
		                  "AND provider='local-test'", {user_c}).rows.at(0).at(0).value();
	};
	auto saved = cipher();
	LAPILLI_CHECK(saved.starts_with("v1:"));
	auto update = oauth;
	update["accessToken"] = app::random_uuid();
	LAPILLI_CHECK(rpc("managed_project", "store_oauth_token", update).at("payload").at("ok") == true);
	LAPILLI_CHECK(cipher() == saved);
	auto token = rpc("managed_project", "get_oauth_token", oauth).at("payload");
	LAPILLI_CHECK(token.at("accessToken") == update.at("accessToken") && token.at("refreshToken") == store.at("refreshToken"));
	LAPILLI_CHECK(token.at("expiresAt") == store.at("expiresAt"));
	LAPILLI_CHECK(rpc("managed_project", "list_oauth_tokens", who).at("payload").size() == 1);
	LAPILLI_CHECK(rpc("managed_project", "delete_oauth_token", oauth).at("payload").at("deleted") == true);
	LAPILLI_CHECK(rpc("managed_project", "get_oauth_token", oauth).at("payload").is_null());
	LAPILLI_CHECK(rpc("profile", "get", who).at("message") == "Service profile_access grant is missing or invalid");
	LAPILLI_CHECK(rpc("managed_project", "get_identity_claims", who).at("type") == "error");
	Json patch{{"profile_access", {{"users", Json::array({user_c})}, {"read", Json::array({"displayName","bio","login"})},
	                               {"write", Json::array({"displayName","bio","avatarUrl"})}}},
	           {"identity_claims", Json::array({"discord_username"})}};
	w.db.query("UPDATE managed_projects SET schema_definition=schema_definition || $1::jsonb WHERE key='livews-proj'", {patch.dump()});
	w.db.query("UPDATE users SET discord_username='profile_test' WHERE id=$1", {user_d});
	LAPILLI_CHECK(rpc("profile", "get", Json{{"userId",user_b}}).at("message") == "User is outside the service profile_access grant");
	LAPILLI_CHECK(rpc("profile", "update", Json{{"userId",user_c},{"role","general"}}).at("message") == "Invalid profile request");
	auto written = rpc("profile","update",Json{{"userId",user_c},{"displayName"," Name "},{"avatarUrl",nullptr},{"bio","About"}}).at("payload");
	LAPILLI_CHECK(written.at("updated") == Json::array({"displayName","avatarUrl","bio"}));
	LAPILLI_CHECK(w.db.query("SELECT display_name_source FROM users WHERE id=$1",{user_d}).rows[0][0] == "user");
	// Explicitly set the privacy state for this test. Other cases share this account.
	w.db.query("UPDATE user_profiles SET privacy=jsonb_build_object('bio',true) WHERE user_id=$1", {user_d});
	auto read = rpc("profile","get",who).at("payload");
	LAPILLI_CHECK(read.at("login") == "dave" && read.at("bio") == "About" && read.at("displayName") == "Name");
	LAPILLI_CHECK(read.at("id").get<std::string>() == user_c && !read.contains("avatarUrl"));
	auto claim = rpc("managed_project","get_identity_claims",who).at("payload");
	LAPILLI_CHECK(claim.at("discord_username") == "profile_test" && !claim.contains("discord_id"));
	Json reverse{{"claim","discord_username"},{"value","profile_test"}};
	LAPILLI_CHECK(rpc("managed_project","resolve_user_by_claim",reverse).at("payload").at("userId").get<std::string>() == user_c);
	w.db.query("UPDATE user_profiles SET privacy='{}' WHERE user_id=$1",{user_d});
	w.db.query("INSERT INTO user_data_optouts(user_id,service_id,category_key) VALUES "
	           "($1,'livews-proj','consent:profile.displayName'),($1,'livews-proj','consent:identity_claim.discord_username')",{user_c});
	read = rpc("profile","get",who).at("payload");
	LAPILLI_CHECK(!read.contains("displayName") && !read.contains("bio"));
	LAPILLI_CHECK(rpc("profile","update",Json{{"userId",user_c},{"displayName","Next"}}).at("type") == "error");
	LAPILLI_CHECK(rpc("managed_project","get_identity_claims",who).at("payload").at("discord_username").is_null());
	LAPILLI_CHECK(rpc("managed_project","resolve_user_by_claim",reverse).at("payload").is_null());
	client.ws.close(websocket::close_code::normal);
}

LAPILLI_TEST("/ws/project: user data, cache invalidation, shared modules, listing and claim denials") {
	auto &w = world();
	Client client;
	client.connect(w.port, "/ws/project", "bearer, " + w.project_token("proj-ws", "livews-proj", 2));
	(void)client.read();
	(void)client.read();
	auto rpc = [&](const std::string &action, const Json &payload) {
		client.send(Json{{"type", "module_request"},
		                 {"module", "managed_project"},
		                 {"action", action + "_user_data"},
		                 {"payload", payload}});
		return client.read_skip_ping();
	};
	const auto def = lapilli::json::parse(R"({
		"identity_claims":["discord_username"],"user_data":{"columns":{
			"nick":{"type":"text","module":"core"},"score":{"type":"integer","module":"team"},
			"tags":{"type":"json","module":"team"},"end_at":{"type":"timestamp","module":"team"},
			"hidden":{"type":"text","module":"team","_deleted":true}}}
	})");
	w.db.query("UPDATE managed_projects SET schema_definition=$1 WHERE key='livews-proj'", {def.dump()});
	w.db.query("CREATE TABLE IF NOT EXISTS project_data_livews_proj(user_id uuid PRIMARY KEY,created_at timestamptz "
	           "DEFAULT now(),"
	           "updated_at timestamptz DEFAULT now(),nick text,score integer,tags jsonb,end_at timestamptz)");
	const std::string cache = "project_data:" + user_c + ":livews-proj";
	w.redis.set_ex(cache, "{}", 300);
	Json who{{"userId", user_c}};
	Json tags = Json::array({"red", "緑"});
	auto write = who;
	write["data"] = Json{{"score", 5}, {"tags", tags}, {"nick", "Nick"}, {"hidden", "unused"}};
	auto saved = rpc("set", write);
	LAPILLI_CHECK(saved.at("payload").at("updated").size() == 3 && !w.redis.get(cache));
	auto data = rpc("get", who).at("payload");
	LAPILLI_CHECK(data.at("score") == 5 && data.at("tags") == tags && !data.contains("hidden"));
	Json query{{"where", {{"score", 5}}},
	           {"activeAt", {{"column", "end_at"}}},
	           {"claims", Json::array({"discord_username"})},
	           {"limit", 1}};
	w.db.query("INSERT INTO user_data_optouts(user_id,service_id,category_key) "
	           "VALUES($1,'livews-proj','consent:identity_claim.discord_username') ON CONFLICT DO NOTHING",
	           {user_c});
	auto result = rpc("list", query).at("payload");
	LAPILLI_CHECK(result.size() == 1 && result.at(0).at("discord_username").is_null() &&
	              result.at(0).at("tags") == tags);
	LAPILLI_CHECK(result.at(0).at("userId").get<std::string>() == user_c);
	LAPILLI_CHECK(rpc("list", Json{{"columns", Json::array({"missing"})}}).at("type") == "error");
	w.db.query("INSERT INTO user_data_optouts(user_id,service_id,category_key) VALUES($1,'livews-proj','module:core')",
	           {user_c});
	LAPILLI_CHECK(rpc("get", who).at("payload").at("nick").is_null());
	LAPILLI_CHECK(rpc("set", write).at("type") == "error");
	w.redis.set_ex(cache, "{}", 300);
	auto clear = who;
	clear["columns"] = Json::array({"score"});
	LAPILLI_CHECK(rpc("delete", clear).at("payload").at("deleted") == clear.at("columns") && !w.redis.get(cache));
	LAPILLI_CHECK(rpc("get", who).at("payload").at("score").is_null());

	auto target = def;
	target["data_sharing"] = Json::array({Json{{"project_key", "livews-proj"},
	                                           {"modules", Json::array({"team"})},
	                                           {"columns", Json::array({"nick", "score"})},
	                                           {"access", "readwrite"}}});
	w.db.query("INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition)"
	           " VALUES('peer-proj','peer_ws','Peer','peer-ws','x',$1)",
	           {target.dump()});
	w.db.query("CREATE TABLE project_data_peer_ws(user_id uuid PRIMARY KEY,created_at timestamptz,updated_at "
	           "timestamptz,score integer)");
	write["targetProjectKey"] = "peer-proj";
	LAPILLI_CHECK(rpc("set", write).at("type") == "error");
	write["data"] = Json{{"score", 7}};
	LAPILLI_CHECK(rpc("set", write).at("payload").at("ok") == true);
	who["targetProjectKey"] = "peer-proj";
	LAPILLI_CHECK((rpc("get", who).at("payload") == Json{{"score", 7}}));
	target["data_sharing"][0]["access"] = "read";
	w.db.query("UPDATE managed_projects SET schema_definition=$1 WHERE key='peer-proj'", {target.dump()});
	LAPILLI_CHECK(rpc("set", write).at("type") == "error");
	client.ws.close(websocket::close_code::normal);
}

LAPILLI_TEST("/ws/project: declared relay pair, consent and module opt-outs, one-use challenge") {
	auto &w = world();
	w.db.query("INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,credential_generation) "
	           "VALUES ('live-relay','live_relay','Relay','relay-ws','x',1)");
	w.db.query("INSERT INTO relay_pairs(from_project_key,to_project_key,bidirectional) VALUES "
	           "('live-relay','livews-proj',true)");
	Client a, b;
	a.connect(w.port, "/ws/project", "bearer, " + w.project_token("proj-ws", "livews-proj", 2));
	b.connect(w.port, "/ws/project", "bearer, " + w.project_token("relay-ws", "live-relay", 1));
	for (auto *c : {&a, &b}) {
		(void)c->read();
		(void)c->read();
	}
	auto rpc = [](Client &c, const std::string &action, const Json &payload) {
		c.send(Json{{"type", "module_request"}, {"module", "managed_relay"}, {"action", action}, {"payload", payload}});
		return c.read_skip_ping();
	};
	Json req{{"target", "live-relay"}, {"userId", user_b}};
	LAPILLI_CHECK(rpc(a, "request_peer", req).at("type") == "error");
	LAPILLI_CHECK(rpc(b, "register_endpoint", Json{{"saWsUrl", "ws://127.0.0.1:34218"}}).at("payload").at("ok") ==
	              true);
	w.db.query(
	    "INSERT INTO user_data_optouts(user_id,service_id,category_key) VALUES($1,'live-relay','consent:profile.bio')",
	    {user_b});
	auto result = rpc(a, "request_peer", req).at("payload");
	LAPILLI_CHECK(result.at("saWsUrl") == "ws://127.0.0.1:34218");
	Json verify{{"challenge", result.at("challenge")}, {"claimedIssuer", "livews-proj"}};
	LAPILLI_CHECK(rpc(b, "verify_challenge", verify).at("payload").at("valid") == true);
	LAPILLI_CHECK(rpc(b, "verify_challenge", verify).at("message") == "challenge not found");
	w.db.query("INSERT INTO user_data_optouts(user_id,service_id,category_key) VALUES($1,'live-relay','module:core')",
	           {user_b});
	LAPILLI_CHECK(rpc(a, "request_peer", req).at("type") == "error");
	LAPILLI_CHECK(rpc(b, "unregister_endpoint", Json::object()).at("payload").at("ok") == true);
	a.ws.close(websocket::close_code::normal);
	b.ws.close(websocket::close_code::normal);
}

LAPILLI_TEST("/ws/project: Voluptas survey status, replace, validation and empty answers") {
	auto &w = world();
	w.db.query("UPDATE managed_projects SET client_id='local-survey',credential_generation=1,is_active=true WHERE "
	           "key='voluptas'");
	Client c;
	c.connect(w.port, "/ws/project", "bearer, " + w.project_token("local-survey", "voluptas", 1));
	(void)c.read();
	(void)c.read();
	auto rpc = [&](const std::string &action, const Json &payload) {
		c.send(
		    Json{{"type", "module_request"}, {"module", "voluptas_survey"}, {"action", action}, {"payload", payload}});
		return c.read_skip_ping();
	};
	auto survey = app::random_uuid();
	Json get{{"userId", user_b}, {"surveyId", survey}};
	auto save = get;
	LAPILLI_CHECK(rpc("get_response", get).at("payload").is_null());
	save["answers"] =
	    Json::array({Json{{"questionId", "b"}, {"intValue", -1}}, Json{{"questionId", "a"}, {"textValue", "日本語"}}});
	auto saved = rpc("save_response", save).at("payload");
	LAPILLI_CHECK(saved.at("answers") == save.at("answers"));
	auto read = rpc("get_response", get).at("payload");
	LAPILLI_CHECK(read.at("answers").at(0).at("textValue") == "日本語" &&
	              read.at("submittedAt") == saved.at("submittedAt"));
	auto status = rpc("list_response_statuses",
	                  Json{{"userId", user_b}, {"surveyIds", Json::array({survey, app::random_uuid()})}});
	LAPILLI_CHECK(status.at("payload").at("answeredSurveyIds") == Json::array({survey}));
	save["answers"].push_back(Json{{"questionId", "b"}, {"intValue", 0}});
	LAPILLI_CHECK(rpc("save_response", save).at("message") == "Voluptas survey command failed");
	save["answers"] = Json::array();
	LAPILLI_CHECK(rpc("save_response", save).at("payload").at("answers").empty());
	LAPILLI_CHECK(rpc("get_response", get).at("payload").at("answers").empty());
	c.ws.close(websocket::close_code::normal);
}

LAPILLI_TEST("/ws/project: rotation and revocation close with 4001; token expiry closes with 4001") {
	auto& w = world();
	// 入れ替え直後に、このプロセスの旧世代の接続を閉じる (project-launch-credential が呼ぶ)。
	Client a;
	a.connect(w.port, "/ws/project?token=" + w.project_token("proj-ws", "livews-proj", 2));
	a.read();
	w.projects.close_before_generation("livews-proj", 2); // 同じ世代は閉じない
	w.projects.close_before_generation("livews-proj", 3);
	LAPILLI_CHECK_EQ(read_until_closed(a), 4001);
	LAPILLI_CHECK(a.ws.reason().reason == "project credential rotated");

	// DB の世代が進んだら次の要求で 4001。
	Client c;
	c.connect(w.port, "/ws/project?token=" + w.project_token("proj-ws", "livews-proj", 2));
	c.read();
	w.db.query("UPDATE managed_projects SET credential_generation = 3 WHERE key = 'livews-proj'");
	c.send(Json{{"type", "module_request"}, {"module", "managed_project"}, {"action", "verify_token"}, {"payload", Json{{"token", "t"}}}});
	LAPILLI_CHECK_EQ(read_until_closed(c), 4001);
	LAPILLI_CHECK(c.ws.reason().reason == "project session expired or revoked");

	// トークンの期限で 4001。
	Client e;
	e.connect(w.port, "/ws/project?token=" + w.project_token("proj-ws", "livews-proj", 3, 2));
	e.read();
	LAPILLI_CHECK_EQ(read_until_closed(e), 4001);
	LAPILLI_CHECK(e.ws.reason().reason == "project token expired");
	// 閉じた接続は登録簿から消える。
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	LAPILLI_CHECK_EQ(w.projects.status("livews-proj").connection_count, std::size_t(0));
	LAPILLI_CHECK(w.projects.status("livews-proj").last_disconnected_at_ms.has_value());
}

LAPILLI_TEST("signup_fields: pending onboarding, shared readwrite scope, revocation and audit redaction") {
	auto &w = world();
	w.db.query(
	    R"(INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition) VALUES
 ('ws-form','ws_form','Form','ws-form-client','unused',
 '{"endpoint":{"frontend_url":"https://onboard.example.test/home"},"user_data":{"columns":{"agreed":{"type":"boolean"}}},
 "signup_fields":{"version":1,"fields":[{"column":"agreed","input":"boolean","required":true,"label":"確認"},
 {"project":"ws-source","column":"nickname","input":"text","label":"名前","required":true},
 {"project":"ws-source","column":"note","input":"textarea","label":"メモ"}]}}'),
 ('ws-source','ws_source','Source','ws-source-client','unused',
 '{"user_data":{"columns":{"nickname":{"type":"text","module":"public"},"note":{"type":"text","module":"private"}}},
 "data_sharing":[{"project_key":"ws-form","access":"readwrite","modules":["public"]},
 {"project_key":"livews-proj","access":"read","columns":["nickname"]}]}'))");
	w.db.query("CREATE TABLE project_data_ws_form(user_id uuid PRIMARY KEY,agreed boolean,updated_at timestamptz)");
	w.db.query(
	    "CREATE TABLE project_data_ws_source(user_id uuid PRIMARY KEY,nickname text,note text,updated_at timestamptz)");
	Client client;
	client.connect(w.port, "/auth?token=" + w.live_token(user_pending));
	auto sid = client.read().at("session_id").get<std::string>();
	auto show = [&](std::string path) {
		return request(client, "signup_fields", "for_return", Json{{"returnTo", path}}).at("payload");
	};
	LAPILLI_CHECK(show("https://onboard.example.test/").is_null());
	LAPILLI_CHECK(show("/login?redirect_uri=https://unknown.example.test/").is_null());
	auto form = show("/composite/login?origin=https%3A%2F%2Fonboard.example.test");
	LAPILLI_CHECK(form.at("fields").size() == 2);
	LAPILLI_CHECK(form.at("fields").at(1).at("sharedWith") == Json::array({"WS Project"}));
	LAPILLI_CHECK(form.at("missingRequired") == Json::array({"agreed", "nickname"}));
	Json input{{"projectKey", "ws-form"}, {"fields", Json{{"agreed", false}, {"note", "excluded"}}}};
	auto send = [&]() { return request(client, "signup_fields", "save", input).at("payload"); };
	auto bad = send();
	LAPILLI_CHECK(bad.at("ok") == false && bad.at("fieldErrors").at("nickname") == "入力してください");
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM project_data_ws_form").empty());
	for (auto key : {"ws-form", "ws-source"})
		w.redis.set_ex("project_data:" + user_pending + ":" + key, "cached", 60);
	input["fields"]["nickname"] = "  Ada  ";
	auto saved = send();
	LAPILLI_CHECK(saved.at("ok") == true && saved.at("fields").empty());
	for (auto key : {"ws-form", "ws-source"})
		LAPILLI_CHECK(!w.redis.get("project_data:" + user_pending + ":" + key));
	LAPILLI_CHECK(
	    !w.db.query("SELECT 1 FROM project_data_ws_form WHERE user_id=$1 AND agreed=false", {user_pending}).empty());
	LAPILLI_CHECK(
	    !w.db.query("SELECT 1 FROM project_data_ws_source WHERE user_id=$1 AND nickname='Ada' AND note IS NULL",
	                {user_pending})
	         .empty());
	LAPILLI_CHECK(!w.db.query("SELECT 1 FROM operation_logs WHERE session_id=$1 AND method='Signup_fields.Save' AND "
	                          "params->>'fields'='[REDACTED]'",
	                          {sid})
	                   .empty());
	w.db.query(
	    R"(UPDATE managed_projects SET schema_definition=jsonb_set(schema_definition,'{data_sharing,0,access}','"read"') WHERE key='ws-source')");
	Client linked;
	linked.connect(w.port, "/auth?token=" + w.live_token(user_d));
	linked.read();
	auto reduced = request(linked, "signup_fields", "for_return",
	                       Json{{"returnTo", "/login?redirect_uri=https://onboard.example.test/next"}});
	LAPILLI_CHECK(reduced.at("payload").at("fields").size() == 1);
	LAPILLI_CHECK(request(linked, "signup_fields", "save", input).at("payload").at("ok") == true);
	LAPILLI_CHECK(!w.db.query("SELECT 1 FROM project_data_ws_form WHERE user_id=$1", {user_c}).empty());
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM project_data_ws_source WHERE user_id=$1", {user_c}).empty());
}

LAPILLI_TEST("consent.decide: pending module decision controls editable fields and history") {
	auto &w = world();
	w.db.query(
	    R"(INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition) VALUES
 ('field-review','field_review','Review','field-review-client','unused',
 '{"user_data":{"columns":{"bio":{"type":"text","module":"social"},"kind":{"type":"text","module":"core"}}},
 "consent":{"version":1,"permissions":[{"key":"user_data.module:social","level":"recommended","purpose":"intro","visible_to":["public"]},
 {"key":"user_data.module:core","level":"required","purpose":"access","visible_to":["self"]}]},
 "signup_fields":{"version":1,"fields":[{"column":"kind","input":"select","required":true,"label":"種別","options":[{"label":"A","value":"a"}]},
 {"column":"bio","input":"textarea","label":"説明","max_length":5}]}}'))");
	w.db.query("CREATE TABLE project_data_field_review(user_id uuid PRIMARY KEY,kind text,bio text,_deleted_columns "
	           "jsonb,updated_at timestamptz)");
	Client c;
	c.connect(w.port, "/auth?token=" + w.live_token(user_b));
	auto sid = c.read().at("session_id").get<std::string>();
	Json p{{"subjectKind", "project"},
	       {"subjectKey", "field-review"},
	       {"recommended", Json::array()},
	       {"fields", Json{{"kind", "other"}, {"bio", "ignored"}}}};
	auto submit = [&]() {
		auto proof = app::issue_action_proof(w.redis, {user_b, "ws:" + sid, "consent.decide", "project:field-review"});
		return request(c, "consent", "decide", p, proof.at("proof").get<std::string>()).at("payload");
	};
	LAPILLI_CHECK(submit().at("fieldErrors").at("kind") == "選択肢から選んでください");
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM user_service_consents WHERE subject_key='field-review'").empty());
	p["fields"]["kind"] = "a";
	auto first = submit();
	LAPILLI_CHECK(first.at("signupFields").at("fields").size() == 1);
	LAPILLI_CHECK(!w.db.query("SELECT 1 FROM project_data_field_review WHERE kind='a' AND bio IS NULL").empty());
	p["recommended"] = Json::array({"user_data.module:social"});
	p["fields"]["bio"] = "Hi";
	auto second = submit();
	auto social = second.at("signupFields").at("fields").at(1);
	LAPILLI_CHECK(social.at("value") == "Hi" && social.at("visibleTo") == Json::array({"public"}));
	LAPILLI_CHECK(!w.db.query("SELECT 1 FROM user_service_consents WHERE subject_key='field-review' AND "
	                          "fields_version=1 AND jsonb_array_length(fields_seen)=2")
	                   .empty());
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM user_data_optouts WHERE service_id='field-review'").empty());
}

LAPILLI_TEST("schema: project and admin WS share additive DDL, ownership, declarations and history") {
	auto &w = world();
	const std::string key = "schema-live", client = "schema-client";
	w.db.query("INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition) "
	           "VALUES($1,'schema_live','Schema',$2,'unused','{}')",
	           {key, client});
	Client root, project;
	root.connect(w.port, "/auth?token=" + w.live_token(user_admin, "admin"));
	auto sid = root.read().at("session_id").get<std::string>();
	auto admin = [&](const std::string &op, const Json &body) {
		auto proof = app::issue_action_proof(w.redis, {user_admin, "ws:" + sid, "managed_project." + op, key});
		return request(root, "managed_project", op, body, proof.at("proof").get<std::string>());
	};
	Json p = lapilli::json::parse(R"({
 "key":"schema-live","identity_claims":["discord_id"],"consent_mode":"enforce",
 "composite_origins":["https://schema.example.test"],"hub_url":"https://schema.example.test",
 "user_data":{"columns":{"nickname":{"type":"text","module":"core","default_value":"O'Reilly","nullable":false},"before":{"type":"integer","module":"core"}}},
 "consent":{"version":2,"permissions":[{"key":"user_data.module:core","level":"required","purpose":"Access","visible_to":["self"]}]},
 "signup_fields":{"version":2,"fields":[{"column":"nickname","input":"text","label":"Name"}]}
 })");
	LAPILLI_CHECK(error_of(request(root, "managed_project", "update_schema", p)) == "Action authentication required");
	auto first = admin("update_schema", p);
	LAPILLI_CHECK(first.at("payload").at("columnsAdded") == Json::array());
	w.db.query("INSERT INTO project_data_schema_live(user_id,\"before\") VALUES($1,4)", {user_b});
	project.connect(w.port, "/ws/project", "bearer, " + w.project_token(client, key, 0));
	(void)project.read();
	(void)project.read();
	auto sync = [&](const Json &body) { return request(project, "managed_project", "update_schema", body); };
	auto sample = lapilli::json::parse(schema_samples);
	auto body = sample.at("submitted");
	body["user_data"] = p.at("user_data");
	auto &cols = body["user_data"]["columns"];
	cols.erase("before");
	cols["counter"] = Json{{"type", "bigint"}, {"module", "core"}, {"default_value", "+012"}};
	body["signup_fields"] = p.at("signup_fields");
	body["signup_fields"]["version"] = 1;
	LAPILLI_CHECK(sync(body).at("message") ==
	              "Invalid signup_fields declaration: signup_fields.version: must not go down (stored 2, got 1)");
	body.erase("signup_fields");
	body["consent"] = p.at("consent");
	body["consent"]["version"] = 1;
	LAPILLI_CHECK(sync(body).at("message").get<std::string>().starts_with("Invalid consent declaration:"));
	body["consent"]["version"] = 2;
	body["consent"]["permissions"][0]["level"] = "recommended";
	LAPILLI_CHECK(sync(body).at("message").get<std::string>().starts_with("Invalid consent declaration:"));
	body.erase("consent");
	const auto cache = "project_data:" + user_b + ":" + key;
	w.redis.set_ex(cache, "{}", 60);
	auto result = sync(body).at("payload");
	LAPILLI_CHECK(result.at("adminOwnedFieldsPreserved") == sample.at("submittedAdminOwned"));
	LAPILLI_CHECK(result.at("columnsAdded") == Json::array({"counter"}) && !w.redis.get(cache));
	LAPILLI_CHECK(
	    !w.db.query("SELECT 1 FROM project_data_schema_live WHERE nickname='O''Reilly' AND \"before\"=4 AND counter=12")
	         .empty());
	w.db.query(R"(INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition) VALUES
	 ('schema-shared','schema_shared','Source','schema-source','unused','{"user_data":{"columns":{"city":{"module":"core","type":"text"}}},
	 "data_sharing":[{"project_key":"schema-live","access":"read","columns":["city"]}]}'))");
	auto shared = body;
	shared["signup_fields"] = lapilli::json::parse(R"({"version":3,"fields":[{"column":"city","project":"schema-shared","input":"text","label":"City"}]})");
	LAPILLI_CHECK(sync(shared).at("message").get<std::string>().find("has no readwrite data_sharing grant") != std::string::npos);
	cols["aaa_new"] = cols.at("counter");
	cols["nickname"]["type"] = "integer";
	cols["nickname"].erase("default_value");
	LAPILLI_CHECK(sync(body).at("message") == "Column type change is not supported: nickname");
	LAPILLI_CHECK(
	    w.db.query(
	            "SELECT 1 FROM pg_attribute WHERE attrelid='project_data_schema_live'::regclass AND attname='aaa_new'")
	        .empty());
	auto history = request(root, "managed_project", "definition_history", Json{{"key", key}}).at("payload");
	LAPILLI_CHECK(history.size() == 2 && history.at(0).at("version") == 2 &&
	              history.at(1).at("appliedBy") == user_admin && history.at(0).at("appliedBy").is_null());
	auto stored = history.at(0).at("definition");
	LAPILLI_CHECK(stored.at("identity_claims") == p.at("identity_claims") &&
	              stored.at("signup_fields").at("version") == 2 &&
	              stored.at("user_data").at("columns").at("before").at("_deleted") == true);
	for (auto op : {"login", "register"})
		LAPILLI_CHECK(request(project, "auth", op).at("message") ==
		              "This sign-in method has been retired. Sign in with a passkey. (password)");
	for (auto op : {"passkey-signup-begin", "passkey-signup-finish"})
		LAPILLI_CHECK(request(project, "auth", op).at("message") == "Create the account in the Cernere sign-in window");
	Json login{
	    {"client_id", client}, {"target", "https://schema.example.test"}, {"code_challenge", std::string(43, 'A')}};
	auto begin = request(project, "auth", "passkey-login-begin", login).at("payload");
	auto challenge = lapilli::json::parse(
	    w.redis.get("passkey:challenge:login:" + begin.at("challengeOwner").get<std::string>()).value());
	LAPILLI_CHECK(challenge.at("intent").at("binding").at("projectKey") == key);
	LAPILLI_CHECK(request(project, "auth", "passkey-login-finish", login).at("message") == "response is required");
	auto rotated = admin("rotate_secret", Json{{"key", key}}).at("payload");
	auto hash = w.db.query("SELECT client_secret_hash FROM managed_projects WHERE key=$1", {key});
	LAPILLI_CHECK(rotated.at("clientId") == client &&
	              core::bcrypt::compare(rotated.at("clientSecret").get<std::string>(), *hash.rows[0][0]));
	LAPILLI_CHECK(admin("delete", Json{{"key", key}}).at("payload").at("message") == "Project deactivated");
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM managed_projects WHERE key=$1 AND is_active", {key}).empty());
}

LAPILLI_TEST("proof: revoke devices and delete an isolated account with federation and facility records") {
	auto &w = world();
	auto id = app::random_uuid(), other = app::random_uuid(), device = app::random_uuid(),
	     facility = app::random_uuid(), fed = app::random_uuid();
	w.db.query("INSERT INTO users(id,login,display_name,role,access_status) "
	           "VALUES($1,'device-user','Device','general','active'),($2,'peer-user','Peer','general','active')",
	           {id, other});
	w.db.query("INSERT INTO device_credentials(id,user_id,client_kind,token_key_id,current_secret_hash,expires_at) "
	           "VALUES($1,$2,'browser','test','unused',now()+interval '1 "
	           "day'),(gen_random_uuid(),$2,'browser','test','unused',now()+interval '1 day')",
	           {device, id});
	Client self, root;
	self.connect(w.port, "/auth?token=" + w.live_token(id));
	auto sid = self.read().at("session_id").get<std::string>();
	auto revoke = [&](const std::string &op, const std::string &resource, const Json &body) {
		auto proof = app::issue_action_proof(w.redis, {id, "ws:" + sid, "device_session." + op, resource});
		return request(self, "device_session", op, body, proof.at("proof").get<std::string>());
	};
	LAPILLI_CHECK(revoke("revoke", device, Json{{"deviceId", device}}).at("payload").at("revoked") == true);
	LAPILLI_CHECK(revoke("revoke_all", id, Json::object()).at("payload").at("revoked") == 1);
	LAPILLI_CHECK(!w.db.query("SELECT 1 FROM users WHERE id=$1 AND auth_epoch=1 AND mfa_revision=1", {id}).empty());
	root.connect(w.port, "/auth?token=" + w.live_token(user_admin, "admin"));
	auto session = root.read().at("session_id").get<std::string>();
	auto erase = [&](const std::string &target) {
		auto proof = app::issue_action_proof(w.redis, {user_admin, "ws:" + session, "user.delete_account", target});
		return request(root, "user", "delete_account", Json{{"userId", target}}, proof.at("proof").get<std::string>());
	};
	w.db.query("INSERT INTO organizations(id,name,slug,created_by) VALUES($1,'Facility','schema-facility',$2)",
	           {facility, other});
	LAPILLI_CHECK(error_of(erase(other)) == "User owns organizations and cannot be deleted");
	w.db.query("INSERT INTO face_consents(id,user_id,policy_version,facility_id) VALUES(gen_random_uuid(),$1,'1',$2)",
	           {id, facility});
	w.db.query("INSERT INTO account_federations(id,subject_id,primary_user_id) VALUES($1,$2,$2)", {fed, id});
	w.db.query("INSERT INTO account_federation_members(federation_id,user_id,joined_via) "
	           "VALUES($1,$2,'founder'),($1,$3,'qr_new_device')",
	           {fed, id, other});
	LAPILLI_CHECK(erase(id).at("payload").at("ok") == true);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM users WHERE id=$1", {id}).empty() &&
	              w.db.query("SELECT 1 FROM account_federations WHERE id=$1", {fed}).empty());
	LAPILLI_CHECK(
	    !w.db.query("SELECT 1 FROM face_revocations WHERE user_id=$1 AND reason='account_deleted'", {id}).empty());
	LAPILLI_CHECK(
	    !w.db.query("SELECT 1 FROM security_events WHERE user_id=$1 AND kind='federation.left'", {other}).empty());
}

LAPILLI_TEST("organization and member: scoped reads, atomic creation, rank limits and immediate revocation") {
	auto &w = world();
	Client root, leader, regular;
	root.connect(w.port, "/auth?token=" + w.live_token(user_admin, "admin"));
	auto sid = root.read().at("session_id").get<std::string>();
	leader.connect(w.port, "/auth?token=" + w.live_token(user_b));
	leader.read();
	regular.connect(w.port, "/auth?token=" + w.live_token(user_d));
	regular.read();
	Json data{{"name", "Local"}, {"slug", "local-ws"}, {"description", "Fixture"}};
	LAPILLI_CHECK(error_of(request(regular, "organization", "create", data)) == "System admin required");
	auto made = request(root, "organization", "create", data).at("payload");
	auto id = made.at("id").get<std::string>();
	Json org{{"organizationId", id}};
	LAPILLI_CHECK(made.size() == 6 && made.at("createdBy") == user_admin && !made.contains("updatedAt"));
	auto list = request(root, "organization", "list").at("payload");
	bool found = false;
	for (auto &row : list)
		if (row.at("id") == id)
			found = row.at("myRole") == "owner" && row.at("createdAt") == made.at("createdAt");
	LAPILLI_CHECK(found);
	auto hidden = [&]() {
		for (auto op : {"get", "presence"})
			LAPILLI_CHECK(error_of(request(regular, "organization", op, org)) == "Organization not found");
		LAPILLI_CHECK(error_of(request(regular, "member", "list", org)) == "Organization not found");
	};
	hidden();
	Json edit{{"organizationId", id}, {"name", "Renamed"}};
	LAPILLI_CHECK(request(root, "organization", "update", edit).at("payload").at("ok") == true);
	Json promote{{"organizationId", id}, {"userId", user_b}, {"role", "leader"}};
	LAPILLI_CHECK(request(root, "member", "add", promote).at("payload").at("ok") == true);
	LAPILLI_CHECK(error_of(request(leader, "organization", "update", edit)) == "System admin required");
	auto view = request(leader, "organization", "get", org).at("payload");
	LAPILLI_CHECK(view.size() == 7 && view.at("name") == "Renamed" && view.at("description") == "Fixture");
	Json add{{"organizationId", id}, {"userId", user_d}, {"role", "owner"}};
	LAPILLI_CHECK(error_of(request(leader, "member", "add", add)) == "Cannot assign a role above your own");
	add["role"] = "unknown";
	LAPILLI_CHECK(error_of(request(leader, "member", "add", add)) == "Unknown organization role: unknown");
	hidden();
	add.erase("role");
	LAPILLI_CHECK(request(leader, "member", "add", add).at("payload").at("ok") == true);
	LAPILLI_CHECK(error_of(request(regular, "member", "add", promote)) == "Insufficient organization permissions");
	auto verify_mail = [&](Client &viewer, bool manager, std::size_t expected = 3) {
		auto rows = request(viewer, "member", "list", org).at("payload");
		LAPILLI_CHECK(rows.size() == expected);
		for (auto &row : rows)
			LAPILLI_CHECK(row.contains("email") == manager && row.contains("joinedAt"));
	};
	verify_mail(regular, false);
	verify_mail(leader, true);
	auto online = request(regular, "organization", "presence", org).at("payload");
	LAPILLI_CHECK(online.size() == 3);
	for (auto &row : online)
		LAPILLI_CHECK(row.size() == 2 && row.at("online") == true && row.contains("userId"));
	auto change = [&](const std::string &op, const std::string &user) {
		auto proof = app::issue_action_proof(w.redis, {user_admin, "ws:" + sid, "member." + op, id + ":" + user});
		Json p{{"organizationId", id}, {"userId", user}};
		if (op == "update_role")
			p["role"] = "member";
		LAPILLI_CHECK(request(root, "member", op, p, proof.at("proof").get<std::string>()).at("payload").at("ok") == true);
	};
	change("update_role", user_b);
	verify_mail(leader, false);
	change("remove", user_d);
	hidden();
	w.db.query("INSERT INTO organization_members(organization_id,user_id,role) VALUES($1,$2,'unknown')",
	           {id, user_d});
	hidden();
	w.db.query("DELETE FROM organization_members WHERE organization_id=$1 AND user_id=$2", {id, user_d});
	change("update_role", user_admin);
	verify_mail(root, false, 2);
	LAPILLI_CHECK(error_of(request(root, "member", "add", add)) == "Insufficient organization permissions");
	auto proof = app::issue_action_proof(w.redis, {user_admin, "ws:" + sid, "organization.delete", id});
	LAPILLI_CHECK(request(root, "organization", "delete", org, proof.at("proof").get<std::string>()).at("payload").at("ok") == true);
}

LAPILLI_TEST("organization: Node role policy for all membership ranks and the non-member administrator") {
	auto &w = world();
	Client root;
	root.connect(w.port, "/auth?token=" + w.live_token(user_admin, "admin"));
	root.read();
	const auto rows = lapilli::json::parse(org_samples);
	for (const auto &row : rows) {
		auto id = app::random_uuid();
		auto role = row.at("actor").get<std::string>();
		w.db.query("INSERT INTO organizations(id,name,slug,created_by) VALUES($1,'Roles',$2,$3)",
		           {id, "roles-" + role, user_admin});
		if (role != "system_admin")
			w.db.query("INSERT INTO organization_members(organization_id,user_id,role) VALUES($1,$2,$3)",
			           {id, user_admin, role});
		w.db.query("INSERT INTO organization_members(organization_id,user_id,role) VALUES($1,$2,'member')",
		           {id, user_d});
		auto list = request(root, "member", "list", Json{{"organizationId", id}}).at("payload");
		LAPILLI_CHECK(!list.empty() && list.at(0).contains("email") == row.at("email").get<bool>());
		for (const auto &item : row.at("additions")) {
			Json p{{"organizationId", id}, {"userId", user_b}, {"role", item.at("role")}};
			auto res = request(root, "member", "add", p);
			auto expected = item.at("error").get<std::string>();
			if (expected.empty())
				LAPILLI_CHECK(res.at("payload").at("ok") == true);
			else
				LAPILLI_CHECK(error_of(res) == expected);
			auto inserted = w.db.query("DELETE FROM organization_members WHERE organization_id=$1 AND user_id=$2 "
			                           "RETURNING role", {id, user_b});
			if (expected.empty())
				LAPILLI_CHECK(inserted.size() == 1 && *inserted.rows.front()[0] == item.at("role").get<std::string>());
			else
				LAPILLI_CHECK(inserted.empty());
		}
		w.db.query("DELETE FROM organizations WHERE id=$1", {id});
	}
}

LAPILLI_TEST("organization proofs: actor rank, role change, member and facility revocations") {
	auto &w = world();
	auto org = app::random_uuid();
	w.db.query("INSERT INTO organizations(id,name,slug,created_by) VALUES($1,'Proof','proof-org',$2)",
	           {org, user_admin});
	w.db.query("INSERT INTO organization_members(organization_id,user_id,role) "
	           "VALUES($1,$2,'owner'),($1,$3,'leader'),($1,$4,'member')",
	           {org, user_admin, user_b, user_d});
	w.db.query("INSERT INTO face_consents(id,user_id,facility_id,policy_version) VALUES(gen_random_uuid(),$1,$2,'1')",
	           {user_b, org});
	Client leader, root;
	leader.connect(w.port, "/auth?token=" + w.live_token(user_b));
	auto sid = leader.read().at("session_id").get<std::string>();
	auto member = [&](const std::string &action, const std::string &target, const std::string &role) {
		auto proof = app::issue_action_proof(w.redis, {user_b, "ws:" + sid, "member." + action, org + ":" + target});
		Json params{{"organizationId", org}, {"userId", target}};
		if (!role.empty())
			params["role"] = role;
		return request(leader, "member", action, params, proof.at("proof").get<std::string>());
	};
	LAPILLI_CHECK(error_of(member("update_role", user_d, "owner")) == "Cannot assign a role above your own");
	LAPILLI_CHECK(member("update_role", user_d, "leader").at("payload").at("ok") == true);
	LAPILLI_CHECK(error_of(member("remove", user_admin, "")) == "Cannot remove a member ranked above you");
	LAPILLI_CHECK(member("remove", user_d, "").at("payload").at("ok") == true);
	root.connect(w.port, "/auth?token=" + w.live_token(user_admin, "admin"));
	auto session = root.read().at("session_id").get<std::string>();
	auto proof = app::issue_action_proof(w.redis, {user_admin, "ws:" + session, "organization.delete", org});
	LAPILLI_CHECK(
	    request(root, "organization", "delete", Json{{"organizationId", org}}, proof.at("proof").get<std::string>())
	        .at("payload")
	        .at("ok") == true);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM organizations WHERE id=$1", {org}).empty());
	LAPILLI_CHECK(
	    w.db.query("SELECT user_id FROM face_revocations WHERE facility_id=$1 AND reason='left_facility'", {org})
	        .size() == 2);
}

LAPILLI_TEST("composite: MFA ticket, device email, resumption, one-shot code and epoch") {
	auto &w = world();
	const auto sample = lapilli::json::parse(composite_sample);
	auto norm = app::composite::normalize(sample.at("fp"));
	LAPILLI_CHECK(norm == sample.at("norm"));
	LAPILLI_CHECK(sample.at("label") == app::composite::label(sample.at("fp")));
	LAPILLI_CHECK(sample.at("hash") == app::composite::device_hash(norm));
	auto uid = app::random_uuid();
	auto secret = app::new_totp_secret();
	w.db.query(
	    "INSERT INTO "
	    "users(id,login,display_name,role,access_status,email,mfa_enabled,mfa_methods,totp_enabled,totp_secret) "
	    "VALUES($1,'composite-user','Composite','general','active','composite@example.test',true,'[\"totp\"]',true,$2)",
	    {uid, core::secret_box::encrypt(*w.config.secret_key, secret)});
	auto mu = app::load_mfa_user(w.db, uid);
	std::string verifier(48, 'v');
	auto challenge = lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(verifier));
	std::string key = "composite-live", origin = "https://composite.example.test";
	w.db.query("INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition) "
	           "VALUES($1,'composite_live','Composite','composite-client','unused',$2)",
	           {key, Json{{"hub_url", origin}, {"composite_origins", Json::array({origin})}}.dump()});
	w.db.query("INSERT INTO user_service_consents(user_id,subject_kind,subject_key,declaration_version,granted,denied) "
	           "VALUES($1,'project',$2,1,'[\"identity.basic\"]','[]')",
	           {uid, key});
	auto token = app::issue_mfa_ticket(w.redis, Json{{"userId", uid},
	                                                 {"snapshot", app::mfa_snapshot(mu)},
	                                                 {"purpose", "composite"},
	                                                 {"binding", nullptr},
	                                                 {"projectKey", key},
	                                                 {"mfaRevision", mu.mfa_revision},
	                                                 {"onsite", nullptr}});
	Json input = {{"mfaToken", token}, {"method", "totp"}, {"code", app::totp_code_at(secret, core::now_ms() / 30000)}};
	Client project;
	project.connect(w.port, "/ws/project", "bearer, " + w.project_token("composite-client", key, 0));
	LAPILLI_CHECK(project.read().at("type") == "connected");
	auto rpc = [&](const Json &payload) {
		project.send(
		    Json{{"type", "module_request"}, {"module", "auth"}, {"action", "mfa-verify"}, {"payload", payload}});
		return project.read_skip_ping();
	};
	input["code_challenge"] = challenge;
	input["client_id"] = "composite-client";
	input["target"] = origin;
	auto wrong = input;
	wrong["target"] = "https://other.example.test";
	LAPILLI_CHECK(rpc(wrong).at("type") == "error");
	wrong = input;
	wrong["userId"] = user_b;
	LAPILLI_CHECK(rpc(wrong).at("message") == "Invalid MFA request");
	wrong = input;
	wrong["code_challenge"] = "invalid";
	LAPILLI_CHECK(rpc(wrong).at("message") == "S256 code_challenge is required");
	wrong = input;
	wrong["code_audience"] = "kiosk";
	LAPILLI_CHECK(rpc(wrong).at("type") == "error");
	for (auto scope : {"other-project", ""}) {
		wrong = input;
		wrong["mfaToken"] = app::issue_mfa_ticket(w.redis, Json{{"userId", uid},
		                                                        {"snapshot", app::mfa_snapshot(mu)},
		                                                        {"purpose", "composite"},
		                                                        {"binding", nullptr},
		                                                        {"projectKey", *scope ? Json(scope) : Json(nullptr)},
		                                                        {"mfaRevision", mu.mfa_revision}});
		LAPILLI_CHECK(rpc(wrong).at("message") == "MFA challenge does not match this operation");
	}
	auto issued = rpc(input).at("payload");
	LAPILLI_CHECK(rpc(input).at("type") == "error");
	auto ticket = issued.at("ticket").get<std::string>();
	auto path = issued.at("wsPath").get<std::string>();
	LAPILLI_CHECK(issued.at("deviceVerificationRequired") == true && path == "/auth/composite-ws?ticket=" + ticket);
	LAPILLI_CHECK(issued.at("wsUrl") == "ws://localhost:5173" + path);
	auto redis_key = "auth_session:" + ticket;
	auto saved = w.redis.get(redis_key).value();
	LAPILLI_CHECK(w.redis.command({"TTL", redis_key}).integer > 590);
	LAPILLI_CHECK(handshake_status(w.port, "/auth/composite-ws") == 401);
	Client first;
	first.connect(w.port, "/auth/composite-ws", "ticket, " + ticket);
	LAPILLI_CHECK(first.accepted_protocol == "ticket" && first.read().at("state") == "pending_device");
	first.send(Json{{"type", "resend"}});
	LAPILLI_CHECK(first.read_skip_ping().at("reason") == "no active challenge");
	first.send(Json{{"type", "device"}});
	LAPILLI_CHECK(first.read_skip_ping().at("reason") == "fingerprint is empty — please retry");
	Json device = {{"type", "device"}, {"payload", sample.at("fp")}};
	first.send(device);
	auto request = first.read_skip_ping();
	LAPILLI_CHECK(request.at("state") == "challenge_pending" &&
	              request.at("data").at("emailMasked") == "c***e@example.test");
	auto dt = request.at("data").at("deviceToken").get<std::string>();
	auto device_key = "device_challenge:" + dt;
	auto record = lapilli::json::parse(w.redis.get(device_key).value());
	LAPILLI_CHECK(record.at("userId") == uid && record.at("hash") == sample.at("hash"));
	first.ws.close(websocket::close_code::normal);
	Client resumed;
	resumed.connect(w.port, path);
	LAPILLI_CHECK(resumed.read().at("data").at("deviceToken") == dt);
	resumed.send(Json{{"type", "verify_code"}, {"code", "invalid"}});
	LAPILLI_CHECK(resumed.read_skip_ping().at("data").at("remainingAttempts") == 4);
	resumed.send(Json{{"type", "resend"}});
	LAPILLI_CHECK(resumed.read_skip_ping().at("data").at("resent") == true);
	std::string code;
	{
		std::lock_guard lock(w.inbox_lock);
		code = w.delivered;
	}
	resumed.send(Json{{"type", "verify_code"}, {"code", code}});
	LAPILLI_CHECK(resumed.read_skip_ping().at("state") == "authenticated");
	auto auth = resumed.read_skip_ping();
	LAPILLI_CHECK(auth.at("type") == "authenticated" && read_until_closed(resumed) == 1000);
	auto consumed =
	    app::consume_auth_code(w.redis, auth.at("authCode").get<std::string>(), {"service", key, "", verifier});
	LAPILLI_CHECK(consumed && consumed->at("subject").at("sub") == uid);
	LAPILLI_CHECK(!w.redis.get(redis_key) && !w.redis.get(device_key) && handshake_status(w.port, path) == 401);
	auto reopen = [&](Client &c) {
		auto copy = lapilli::json::parse(saved);
		auto fresh = app::random_uuid();
		copy["ticket"] = fresh;
		w.redis.set_ex("auth_session:" + fresh, copy.dump(), 600);
		c.connect(w.port, "/auth/composite-ws?ticket=" + fresh);
		LAPILLI_CHECK(c.read().at("state") == "pending_device");
	};
	w.db.query("UPDATE user_service_consents SET revoked_at=now() WHERE user_id=$1", {uid});
	Client known;
	reopen(known);
	known.send(device);
	auto blocked = known.read_skip_ping();
	LAPILLI_CHECK(blocked.at("type") == "consent_required" && !blocked.contains("authCode") &&
	              read_until_closed(known) == 1000);
	// The Node hash omits nested OS fields. A hash match alone cannot authorize a changed fingerprint.
	Client changed;
	reopen(changed);
	auto other = device;
	other["payload"]["machine"]["os"] = "Other";
	changed.send(other);
	auto challenge_state = changed.read_skip_ping();
	LAPILLI_CHECK(challenge_state.at("state") == "challenge_pending");
	auto pending_key = "device_challenge:" + challenge_state.at("data").at("deviceToken").get<std::string>();
	for (int left = 4; left >= 0; --left) {
		changed.send(Json{{"type", "verify_code"}, {"code", "invalid"}});
		auto response = changed.read_skip_ping();
		if (left) {
			LAPILLI_CHECK(response.at("data").at("remainingAttempts") == left);
		} else {
			LAPILLI_CHECK(response.at("retryable") == false && read_until_closed(changed) == 4403);
			LAPILLI_CHECK(!w.redis.get(pending_key));
		}
	}
	Client revoked;
	reopen(revoked);
	w.db.query("UPDATE users SET auth_epoch=auth_epoch+1 WHERE id=$1", {uid});
	revoked.send(device);
	LAPILLI_CHECK(revoked.read_skip_ping().at("reason") == "session expired" && read_until_closed(revoked) == 4401);
}

LAPILLI_TEST("account_recovery: scoped administrator grants, freeze and revoke") {
	auto &w = world();
	Client admin;
	admin.connect(w.port, "/auth?token=" + w.live_token(user_admin, "admin"));
	auto sid = admin.read().at("session_id").get<std::string>();
	auto rpc = [&](const std::string &op, const Json &body, const std::string &resource) {
		auto proof = app::issue_action_proof(w.redis, {user_admin, "ws:" + sid, "account_recovery." + op, resource});
		return request(admin, "account_recovery", op, body, proof.at("proof").get<std::string>());
	};
	Json p = {{"userId", user_b}, {"revokeAllExistingPasskeys", true}};
	LAPILLI_CHECK(error_of(request(admin, "account_recovery", "issue", p)) == "Action authentication required");
	auto issued = rpc("issue", p, user_b).at("payload");
	auto id = issued.at("grantId").get<std::string>();
	auto hash = lapilli::crypto::sha256_hex(issued.at("token").get<std::string>());
	LAPILLI_CHECK(!w.db.query("SELECT 1 FROM registration_grants WHERE id=$1 AND token_hash=$2 AND used_at IS NULL AND "
	                          "subject_user_id=$3",
	                          {id, hash, user_b})
	                   .empty());
	LAPILLI_CHECK(rpc("freeze", Json{{"userId", user_b}}, user_b).at("payload").at("frozen") == false);
	auto target=app::random_uuid(), request_id=app::random_uuid();
	w.db.query("INSERT INTO users(id,login,display_name,role,access_status) VALUES($1,'hold','Hold','general','active')",{target});
	w.db.query("INSERT INTO user_recovery_codes(id,user_id,secret_digest,key_id,generation) VALUES('hold-test',$1,'unused','test',1)",{target});
	w.db.query("INSERT INTO passkey_candidates(id,user_id,purpose,credential_id,public_key) VALUES($1,$2,'recovery','hold-key','unused')",
	           {request_id,target});
	w.db.query("INSERT INTO recovery_requests(id,user_id,recovery_code_id,candidate_id,auth_epoch,recovery_generation,eligible_at) "
	           "VALUES($1,$2,'hold-test',$1,0,1,now()+interval '24 hours')",{request_id,target});
	Json hold{{"userId",target}};
	LAPILLI_CHECK(error_of(request(admin,"account_recovery","freeze",hold))=="Action authentication required");
	LAPILLI_CHECK(!error_of(rpc("freeze",hold,user_b)).empty());
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM recovery_requests WHERE id=$1 AND frozen_at IS NULL",{request_id}).size()==1);
	LAPILLI_CHECK(rpc("freeze",hold,target).at("payload").at("frozen")==true);
	LAPILLI_CHECK(rpc("freeze",hold,target).at("payload").at("frozen")==false);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM recovery_requests WHERE id=$1 AND frozen_at IS NOT NULL AND completed_at IS NULL",
	                         {request_id}).size()==1);
	LAPILLI_CHECK(rpc("revoke", Json{{"grantId", id}}, id).at("payload").at("revoked") == true);
	LAPILLI_CHECK(rpc("revoke", Json{{"grantId", id}}, id).at("payload").at("revoked") == false);
}
LAPILLI_TEST("/auth managed_project: admin registration, atomic validation, collision-safe storage and history") {
	auto &w = world();
	Client root, ordinary;
	root.connect(w.port, "/auth?token=" + w.live_token(user_admin, "admin"));
	root.read();
	ordinary.connect(w.port, "/auth?token=" + w.live_token(user_b));
	ordinary.read();
	Json data = Json{{"project", Json{{"key", "Livews-proj"}, {"name", "Registration"}}},
	                 {"user_data", Json{{"columns", Json{{"note", Json{{"type", "text"}, {"module", "core"}}}}}}}};
	auto run = [&]() { return request(root, "managed_project", "register", data); };
	LAPILLI_CHECK(error_of(request(ordinary, "managed_project", "register", data)) == "System admin required");
	data["hub_url"] = "http://invalid.test";
	LAPILLI_CHECK(error_of(run()).find("hub_url") != std::string::npos);
	LAPILLI_CHECK(w.db.query("SELECT key FROM managed_projects WHERE key='Livews-proj'").empty());
	data.erase("hub_url");
	auto result = run().at("payload");
	auto client = result.at("clientId").get<std::string>(), secret = result.at("clientSecret").get<std::string>();
	LAPILLI_CHECK(result.at("key") == "Livews-proj" && result.at("tableCreated") == false &&
	              result.at("columnsAdded").empty());
	auto row = w.db.query("SELECT client_secret_hash,storage_slug FROM managed_projects WHERE client_id=$1", {client});
	LAPILLI_CHECK(row.size() == 1 && row.rows[0][1] == "livews_proj_2" &&
	              core::bcrypt::compare(secret, *row.rows[0][0]));
	LAPILLI_CHECK(w.db.query("SELECT note FROM project_data_livews_proj_2").empty());
	LAPILLI_CHECK(error_of(run()) == "Project 'Livews-proj' already exists");
	auto history = request(root, "managed_project", "definition_history", Json{{"key", "Livews-proj"}}).at("payload");
	LAPILLI_CHECK(history.size() == 1 && history.dump().find(secret) == std::string::npos);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM operation_logs WHERE params::text LIKE $1", {"%" + secret + "%"}).empty());
	// 無効にした project の再登録は、資格情報と保存済みの列を変えずに有効へ戻し、定義は丸ごと置き換える。
	w.db.query(R"(UPDATE managed_projects SET is_active=false,description='old',
	              schema_definition=schema_definition||'{"endpoint":{"url":"https://old.test","same_server":false}}' WHERE key='Livews-proj')");
	data["project"] = Json{{"key", "Livews-proj"}, {"name", "Again"}};
	data["user_data"]["columns"] = Json{{"extra", Json{{"type", "integer"}, {"module", "core"}}}};
	LAPILLI_CHECK(error_of(request(ordinary, "managed_project", "register", data)) == "System admin required");
	LAPILLI_CHECK((run().at("payload") == Json{{"message", "Project reactivated"}, {"key", "Livews-proj"}, {"columnsAdded", {"extra"}}}));
	const auto again = w.db.query("SELECT client_id,client_secret_hash,is_active::text,name,description,schema_definition::text FROM managed_projects WHERE key='Livews-proj'");
	LAPILLI_CHECK(again.rows[0][0] == client && again.rows[0][1] == row.rows[0][0] && again.rows[0][2] == "true" && again.rows[0][3] == "Again" && again.rows[0][4] == "");
	const auto definition = Json::parse(*again.rows[0][5]);
	LAPILLI_CHECK(!definition.contains("endpoint") && definition.at("user_data").at("columns").size() == 1);
	LAPILLI_CHECK(w.db.query("SELECT note, extra FROM project_data_livews_proj_2").empty());
	LAPILLI_CHECK(error_of(run()) == "Project 'Livews-proj' already exists");
}

LAPILLI_TEST("login_alert: scoped Google start through SES, failure cleanup and one-time verification") {
	auto &w = world();
	Client c;
	c.connect(w.port, "/auth?token=" + w.live_token(user_b));
	auto sid = c.read().at("session_id").get<std::string>();
	auto proof = [&](const std::string &channel) {
		return app::issue_action_proof(w.redis, {user_b, "ws:" + sid, "login_alert.manage", channel})
		    .at("proof").get<std::string>();
	};
	Json target{{"channel", "google"}};
	auto start = [&](const std::string &ticket) { return request(c, "login_alert", "start", target, ticket); };
	LAPILLI_CHECK(error_of(start("")) == "Action authentication required");
	LAPILLI_CHECK(error_of(start(proof("google"))) == "Link your Google account first");
	LAPILLI_CHECK_EQ(error_of(request(c, "login_alert", "start", Json{{"channel", "discord"}}, proof("discord"))), std::string("Link your Discord account first"));
	w.db.query("UPDATE users SET google_verified_email='alerts@example.test' WHERE id=$1", {user_b});
	LAPILLI_CHECK(!error_of(start(proof("discord"))).empty());
	w.fail_alert = true;
	auto failed = proof("google");
	LAPILLI_CHECK(error_of(start(failed)) == "The confirmation message could not be delivered");
	LAPILLI_CHECK(w.db.query("SELECT id FROM login_alert_targets WHERE user_id=$1 AND removed_at IS NOT NULL "
	                         "AND verification_digest IS NULL AND verified_at IS NULL", {user_b}).size() == 1);
	w.fail_alert = false;
	LAPILLI_CHECK(!error_of(start(failed)).empty());
	auto ticket = proof("google");
	LAPILLI_CHECK(start(ticket).at("payload").at("sent") == true);
	LAPILLI_CHECK(!error_of(start(ticket)).empty());
	std::string code;
	{
		std::lock_guard lock(w.inbox_lock);
		LAPILLI_CHECK(w.alert.to == "alerts@example.test" && w.alert.subject == sample_alert_subject);
		auto offset = std::string(sample_alert_body).find("012345");
		code = w.alert.text.substr(offset, 6);
		LAPILLI_CHECK(w.alert.text.replace(offset, 6, "012345") == sample_alert_body);
	}
	auto pending = w.db.query("SELECT id,verification_digest FROM login_alert_targets WHERE user_id=$1 "
	                          "AND removed_at IS NULL AND verified_at IS NULL AND "
	                          "verification_expires_at-created_at=interval '10 minutes'", {user_b});
	LAPILLI_CHECK(pending.size() == 1);
	auto digest = lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(*pending.rows.front()[0] + ":" + code));
	LAPILLI_CHECK(pending.rows.front()[1] == digest);
	Json confirm{{"channel", "google"}, {"code", code}};
	LAPILLI_CHECK(request(c, "login_alert", "verify", confirm).at("payload").at("verified") == true);
	LAPILLI_CHECK(!error_of(request(c, "login_alert", "verify", confirm)).empty());
	LAPILLI_CHECK(error_of(start(proof("google"))) == "This notification target is already active");
	LAPILLI_CHECK(request(c, "login_alert", "remove", target, proof("google")).at("payload").at("removed") == true);
}

LAPILLI_TEST("login_alert: Node digest, persistent attempts, linked address, scoped removal and outbox") {
	auto &w = world();
	Client c;
	c.connect(w.port, "/auth?token=" + w.live_token(user_admin, "admin"));
	auto sid = c.read().at("session_id").get<std::string>();
	Json channel{{"channel", "google"}};
	LAPILLI_CHECK(error_of(request(c, "login_alert", "start", channel)) == "Action authentication required");
	w.db.query("UPDATE users SET google_verified_email='linked@example.test' WHERE id=$1", {user_admin});
	// Node crypto SHA-256(targetId + ':' + '012345').digest('base64url')
	w.db.query("INSERT INTO login_alert_targets(id,user_id,channel,address,verification_digest,verification_expires_at) "
	           "VALUES('33333333-0000-4000-8000-000000000001',$1,'google','old@example.test',"
	           "'Bg-hAYrYNT6hD-elIvPTktIAr3yvQquQ3naqLXIvV4Y',now()+interval '10 minutes')", {user_admin});
	auto verify = [&](const char *code) { return request(c, "login_alert", "verify", Json{{"channel","google"},{"code",code}}); };
	LAPILLI_CHECK(error_of(verify("012345")) == "The code has expired; send a new one");
	w.db.query("UPDATE login_alert_targets SET address='linked@example.test' WHERE user_id=$1", {user_admin});
	for (int i=0; i<5; ++i) LAPILLI_CHECK(error_of(verify("987654")) == "The code does not match");
	LAPILLI_CHECK(error_of(verify("012345")) == "The code has expired; send a new one");
	LAPILLI_CHECK(w.db.query("UPDATE login_alert_targets SET verification_attempts=0 WHERE user_id=$1 "
	                         "AND verification_attempts=5 RETURNING id", {user_admin}).size()==1);
	LAPILLI_CHECK(verify("012345").at("payload").at("verified")==true);
	LAPILLI_CHECK(error_of(verify("012345")) == "The code has expired; send a new one");
	auto view = request(c, "login_alert", "list").at("payload");
	LAPILLI_CHECK(view.at("linked").at("google")==true && view.at("targets").at(0).at("verified")==true);
	LAPILLI_CHECK(view.dump().find("example.test")==std::string::npos);
	LAPILLI_CHECK(error_of(request(c, "login_alert", "remove", channel))=="Action authentication required");
	auto proof = [&](const std::string &resource) {
		return app::issue_action_proof(w.redis, {user_admin,"ws:"+sid,"login_alert.manage",resource}).at("proof").get<std::string>();
	};
	LAPILLI_CHECK(!error_of(request(c,"login_alert","remove",channel,proof("discord"))).empty());
	auto valid = proof("google");
	LAPILLI_CHECK(request(c,"login_alert","remove",channel,valid).at("payload").at("removed")==true);
	LAPILLI_CHECK(!error_of(request(c,"login_alert","remove",channel,valid)).empty());
	LAPILLI_CHECK(request(c,"login_alert","list").at("payload").at("targets").empty());
	LAPILLI_CHECK(w.db.query("SELECT e.kind FROM notification_outbox o JOIN security_events e ON e.id=o.event_id "
	                         "WHERE e.user_id=$1 AND e.kind='alert_target.removed' AND o.target_ref='linked@example.test'",
	                         {user_admin}).size()==1);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM operation_logs WHERE method LIKE '%login_alert%' AND params::text ~ '012345|987654'").empty());
}

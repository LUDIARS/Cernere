// Domain: native-live-verification
// ブラウザ向けの口 (画面・公開してよい API・WebSocket) を、ソケット越しに確かめる。

#include <boost/beast/websocket.hpp>

#include <chrono>
#include <fstream>
#include <thread>

#include "app/browser.hpp"
#include "live_world.hpp"

namespace cr::test {

static const RequireEnv needed{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

World& world() {
	static World made;
	return made;
}

namespace {

namespace fs = std::filesystem;
namespace websocket = beast::websocket;

/** 試験用の画面のファイル。 */
struct Files {
	fs::path root = fs::temp_directory_path() / ("cernere-web-" + app::random_uuid());
	Files() {
		fs::create_directories(root / "assets");
		put("index.html", "<!doctype html><title>screens</title>");
		put("assets/app-1234.js", "export {}");
		put("notes.md", "not served");
		put(".secret.js", "not served");
		fs::create_symlink("/etc/hostname", root / "outside.js");
	}
	~Files() {
		std::error_code ignored;
		fs::remove_all(root, ignored);
	}
	Files(const Files&) = delete;
	Files& operator=(const Files&) = delete;
	void put(const std::string& name, const std::string& text) const { std::ofstream(root / name) << text; }
	[[nodiscard]] core::EnvSource env(std::map<std::string, std::string> extra = {}) const {
		extra.try_emplace("CERNERE_WEB_ROOT", root.string());
		extra.try_emplace("CERNERE_WEB_PORT", "1");
		return [values = std::move(extra)](const std::string& key) { return values.contains(key) ? std::optional(values.at(key)) : std::nullopt; };
	}
};

/** World と同じ依存で、ブラウザ向けの口も持つサーバ。 */
struct Site {
	Files files;
	std::unique_ptr<app::WsServer> server;
	unsigned short port = 0;
	Site() {
		auto& w = world();
		server = std::make_unique<app::WsServer>(
		    app::ServerDeps{w.config, w.db, w.redis, *w.sessions, *w.dispatcher, w.registry, w.projects, w.project_dispatcher, nullptr, &w.external, nullptr, w.chains.get()});
		server->listen("127.0.0.1", 0);
		port = server->listen_browser("127.0.0.1", 0, app::front::load_browser(files.env(), w.config));
		server->start();
	}
};

using Answer = http::response<http::string_body>;

Answer ask(unsigned short port, http::verb verb, const std::string& target, const std::vector<std::pair<std::string, std::string>>& headers = {}, const std::string& body = {}) {
	asio::io_context io;
	tcp::socket socket(io);
	socket.connect({asio::ip::make_address("127.0.0.1"), port});
	http::request<http::string_body> request{verb, target, 11};
	request.set(http::field::host, "id.example.test");
	for (const auto& [name, value] : headers) request.insert(name, value);
	request.body() = body;
	if (!body.empty()) request.prepare_payload();
	http::write(socket, request);
	beast::flat_buffer buffer;
	http::response_parser<http::string_body> parser;
	if (verb == http::verb::head) parser.skip(true);
	http::read(socket, buffer, parser);
	return parser.release();
}

const std::string self_only = "frame-ancestors 'self'; object-src 'none'; base-uri 'self'";

} // namespace

LAPILLI_TEST("browser: screens, unknown files, methods and headers") {
	const Site site;
	for (const std::string path : {"/", "/login", "/oidc/consent?request_id=1", "/composite/login?origin=https%3A%2F%2Fservice.example&state=a"}) {
		const auto answer = ask(site.port, http::verb::get, path);
		LAPILLI_CHECK_EQ(answer.result_int(), 200u);
		LAPILLI_CHECK(answer.body().contains("<title>screens</title>"));
		LAPILLI_CHECK_EQ(std::string(answer["Content-Security-Policy"]), self_only);
		LAPILLI_CHECK_EQ(std::string(answer["X-Content-Type-Options"]), std::string("nosniff"));
		LAPILLI_CHECK_EQ(std::string(answer["Cache-Control"]), std::string("no-cache"));
		LAPILLI_CHECK(answer["Cross-Origin-Opener-Policy"].empty());
	}
	const auto script = ask(site.port, http::verb::get, "/assets/app-1234.js");
	LAPILLI_CHECK_EQ(script.body(), std::string("export {}"));
	LAPILLI_CHECK(std::string(script["Cache-Control"]).contains("immutable"));
	for (const std::string path : {"/notes.md", "/.secret.js", "/outside.js", "/assets/none.js", "/%61", "/health", "/api/health"}) LAPILLI_CHECK_EQ(ask(site.port, http::verb::get, path).result_int(), 404u);
	for (const std::string path : {"/a%2Fb", "/x/../login", "//other"}) LAPILLI_CHECK_EQ(ask(site.port, http::verb::get, path).result_int(), 400u);
	const auto posted = ask(site.port, http::verb::post, "/login", {}, "x");
	LAPILLI_CHECK(posted.result_int() == 405 && posted["Allow"] == "GET, HEAD");
	const auto head = ask(site.port, http::verb::head, "/login");
	LAPILLI_CHECK(head.result_int() == 200 && head.body().empty());
	LAPILLI_CHECK_EQ(ask(site.port, http::verb::get, "/api/auth/me", {}, "x").result_int(), 400u);
}

LAPILLI_TEST("browser: the public API answers as on the other listener") {
	const Site site;
	auto& w = world();
	LAPILLI_CHECK_EQ(ask(site.port, http::verb::get, "/api/auth/me").result_int(), 401u);
	const auto me = ask(site.port, http::verb::get, "/api/auth/me", {{"Authorization", "Bearer " + w.token_for(alice)}});
	LAPILLI_CHECK(me.result_int() == 200 && Json::parse(me.body()).at("id") == alice);
	LAPILLI_CHECK_EQ(ask(site.port, http::verb::get, "/api/none").result_int(), 404u);
	LAPILLI_CHECK_EQ(ask(site.port, http::verb::get, "/oidc/admin.js").result_int(), 404u);
}

LAPILLI_TEST("browser: only one well-formed forwarded address counts, and only from a trusted proxy") {
	const Site site;
	auto& w = world();
	// 失敗したログインの記録に残る IP で、サーバがどう読んだかを見る。
	const auto seen = [&](const std::vector<std::pair<std::string, std::string>>& headers) {
		for (const auto& key : w.redis.command({"KEYS", "ratelimit:*"}).elements) w.redis.command({"DEL", key.str});
		auto all = headers;
		all.emplace_back("Content-Type", "application/json");
		ask(site.port, http::verb::post, "/api/auth/login", all, R"({"grant_type":"project_credentials","client_id":"none","client_secret":"none"})");
		std::string keys;
		for (const auto& key : w.redis.command({"KEYS", "ratelimit:*"}).elements) keys += key.str + " ";
		return keys;
	};
	LAPILLI_CHECK(seen({{"CF-Connecting-IP", "192.0.2.7"}}).contains("192.0.2.7"));
	for (const auto& headers : std::vector<std::vector<std::pair<std::string, std::string>>>{
	         {{"CF-Connecting-IP", "192.0.2.7"}, {"CF-Connecting-IP", "192.0.2.8"}}, {{"CF-Connecting-IP", "192.0.2.7, 192.0.2.8"}}, {{"CF-Connecting-IP", "nobody"}}}) {
		const auto keys = seen(headers);
		LAPILLI_CHECK(keys.contains("127.0.0.1") && !keys.contains("192.0.2"));
	}
	w.config.trusted_proxies.clear();
	const auto untrusted = seen({{"CF-Connecting-IP", "192.0.2.7"}});
	w.config.trusted_proxies.insert("127.0.0.1");
	LAPILLI_CHECK(untrusted.contains("127.0.0.1") && !untrusted.contains("192.0.2"));
}

LAPILLI_TEST("browser: embedding origins come from the registered services, and screens close when they cannot be read") {
	auto& w = world();
	w.db.query("INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition) VALUES('browser','browser','Browser','browser-client','unused',"
	           R"('{"composite_origins":["https://service.example.test"]}'))");
	{
		const Site site;
		LAPILLI_CHECK_EQ(std::string(ask(site.port, http::verb::get, "/composite/login")["Content-Security-Policy"]),
		                 std::string("frame-ancestors 'self' https://service.example.test; object-src 'none'; base-uri 'self'"));
	}
	w.db.query("ALTER TABLE managed_projects RENAME TO managed_projects_away");
	{
		const Site site;
		const auto closed = ask(site.port, http::verb::get, "/login");
		LAPILLI_CHECK_EQ(closed.result_int(), 503u);
		LAPILLI_CHECK_EQ(std::string(closed["Content-Security-Policy"]), std::string("frame-ancestors 'none'"));
		LAPILLI_CHECK(!closed.body().contains("managed_projects"));
		// 読めるようになれば、すぐに開く (失敗は覚えない)。
		w.db.query("ALTER TABLE managed_projects_away RENAME TO managed_projects");
		LAPILLI_CHECK_EQ(ask(site.port, http::verb::get, "/login").result_int(), 200u);
	}
	w.db.query("DELETE FROM managed_projects WHERE key = 'browser'");
}

LAPILLI_TEST("browser: many visitors at once, then a stop with a WebSocket still open") {
	Site site;
	std::atomic<int> good{0};
	{
		std::vector<std::jthread> visitors;
		for (int i = 0; i < 16; ++i) {
			visitors.emplace_back([&, i] {
				for (int turn = 0; turn < 20; ++turn) {
					if (ask(site.port, http::verb::get, (i + turn) % 2 == 0 ? "/login" : "/api/auth/me").result_int() == ((i + turn) % 2 == 0 ? 200u : 401u)) ++good;
				}
			});
		}
	}
	LAPILLI_CHECK_EQ(good.load(), 320);

	asio::io_context io;
	websocket::stream<tcp::socket> stray(io);
	stray.next_layer().connect({asio::ip::make_address("127.0.0.1"), site.port});
	boost::system::error_code refused;
	stray.handshake("id.example.test", "/ws/other", refused);
	LAPILLI_CHECK(refused == websocket::error::upgrade_declined);

	websocket::stream<tcp::socket> person(io);
	person.next_layer().connect({asio::ip::make_address("127.0.0.1"), site.port});
	person.handshake("id.example.test", "/auth?token=" + world().token_for(alice));
	beast::flat_buffer first;
	person.read(first);
	LAPILLI_CHECK(beast::buffers_to_string(first.data()).contains("connected"));

	const auto begun = std::chrono::steady_clock::now();
	site.server->stop();
	LAPILLI_CHECK(std::chrono::steady_clock::now() - begun < std::chrono::seconds(4));
	boost::system::error_code gone;
	beast::flat_buffer rest;
	while (!gone) person.read(rest, gone);
	tcp::socket late(io);
	boost::system::error_code closed;
	late.connect({asio::ip::make_address("127.0.0.1"), site.port}, closed);
	LAPILLI_CHECK(closed.failed());
}

LAPILLI_TEST("browser: settings that cannot work stop the start") {
	const Files files;
	auto& config = world().config;
	const auto fails = [&](std::map<std::string, std::string> values) {
		try {
			app::front::load_browser(files.env(std::move(values)), config);
		} catch (const core::ConfigError&) {
			return true;
		}
		return false;
	};
	LAPILLI_CHECK(!fails({}));
	LAPILLI_CHECK(fails({{"CERNERE_WEB_PORT", std::to_string(config.listen_port)}}));
	LAPILLI_CHECK(fails({{"CERNERE_WEB_ROOT", (files.root / "none").string()}}));
	LAPILLI_CHECK(fails({{"CERNERE_WEB_ROOT", (files.root / "assets").string()}}));
	LAPILLI_CHECK(fails({{"CERNERE_OWNER_RECEIVER", "https://127.0.0.1:8443"}}));
	LAPILLI_CHECK(app::front::load_browser([](const std::string&) { return std::optional<std::string>(); }, config) == nullptr);
	LAPILLI_CHECK_THROWS_AS(app::front::load_browser([](const std::string& key) { return key == "CERNERE_WEB_ROOT" ? std::optional<std::string>("x") : std::nullopt; }, config), core::ConfigError);
}

} // namespace cr::test

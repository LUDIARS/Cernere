// Domain: native-live-verification
// ブラウザ向けの口 (画面・公開してよい API・WebSocket) を、ソケット越しに確かめる。

#include <boost/beast/websocket.hpp>

#include <chrono>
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

namespace websocket = beast::websocket;

/** 口の設定。port は、待ち受けのときに別の番号を渡すので、何でもよい。 */
core::EnvSource settings(std::map<std::string, std::string> extra = {}) {
	extra.try_emplace("CERNERE_WEB_PORT", "1");
	return [values = std::move(extra)](const std::string& key) { return values.contains(key) ? std::optional(values.at(key)) : std::nullopt; };
}

/** World と同じ依存で、ブラウザ向けの口も持つサーバ。 */
struct Site {
	std::unique_ptr<app::WsServer> server;
	unsigned short port = 0;
	Site() {
		auto& w = world();
		server = std::make_unique<app::WsServer>(
		    app::ServerDeps{w.config, w.db, w.redis, *w.sessions, *w.dispatcher, w.registry, w.projects, w.project_dispatcher, nullptr, &w.external, nullptr, w.chains.get()});
		server->listen("127.0.0.1", 0);
		port = server->listen_browser("127.0.0.1", 0, app::front::load_browser(settings(), w.config, app::screens::embedded_files()));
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

const std::string rest = "; object-src 'none'; base-uri 'self'; default-src 'self'; img-src 'self' data: blob:; form-action 'self'";

/** 画面の中身を、本人として求める。 */
Answer part(unsigned short port, const std::string& path, const std::string& user, const std::string& form = {}, const std::string& proof = {}) {
	std::vector<std::pair<std::string, std::string>> headers{{"Content-Type", "application/x-www-form-urlencoded"}};
	if (!user.empty()) headers.emplace_back("Authorization", "Bearer " + world().token_for(user));
	if (!proof.empty()) headers.emplace_back("X-Cernere-Action-Proof", proof);
	return ask(port, http::verb::post, "/screen" + path, headers, form);
}

} // namespace

LAPILLI_TEST("browser: screens, unknown files, methods and headers") {
	const Site site;
	for (const std::string path : {"/", "/login", "/oidc/consent?request_id=1", "/composite/login?origin=https%3A%2F%2Fservice.example&state=a"}) {
		const auto answer = ask(site.port, http::verb::get, path);
		LAPILLI_CHECK_EQ(answer.result_int(), 200u);
		LAPILLI_CHECK(answer.body().contains(" - Cernere</title>"));
		LAPILLI_CHECK_EQ(std::string(answer["Content-Security-Policy"]), std::string(path == "/" ? "frame-ancestors 'none'" : "frame-ancestors 'self'") + rest);
		LAPILLI_CHECK_EQ(std::string(answer["X-Content-Type-Options"]), std::string("nosniff"));
		LAPILLI_CHECK_EQ(std::string(answer["Cache-Control"]), std::string("no-store"));
		LAPILLI_CHECK(answer["Cross-Origin-Opener-Policy"].empty());
	}
	// 画面が指す script と CSS は、全部この口から取れる。
	const auto page = ask(site.port, http::verb::get, "/login").body();
	for (const std::string kind : {"/css/app.css", "/js/login.js"}) {
		const auto end = page.find(kind), begin = page.rfind("/assets/", end);
		LAPILLI_CHECK(end != std::string::npos);
		const auto file = ask(site.port, http::verb::get, page.substr(begin, end - begin) + kind);
		LAPILLI_CHECK(file.result_int() == 200 && std::string(file["Cache-Control"]).contains("immutable"));
	}
	LAPILLI_CHECK_EQ(ask(site.port, http::verb::get, "/favicon.svg").result_int(), 200u);
	for (const std::string path : {"/.secret.js", "/assets/none.js", "/%61", "/health", "/api/health", "/nothing"}) LAPILLI_CHECK_EQ(ask(site.port, http::verb::get, path).result_int(), 404u);
	for (const std::string path : {"/a%2Fb", "/x/../login", "//other"}) LAPILLI_CHECK_EQ(ask(site.port, http::verb::get, path).result_int(), 400u);
	const auto posted = ask(site.port, http::verb::post, "/login", {}, "x");
	LAPILLI_CHECK(posted.result_int() == 405 && posted["Allow"] == "GET, HEAD");
	const auto fetched = ask(site.port, http::verb::get, "/screen/");
	LAPILLI_CHECK(fetched.result_int() == 405 && fetched["Allow"] == "POST");
	const auto head = ask(site.port, http::verb::head, "/login");
	LAPILLI_CHECK(head.result_int() == 200 && head.body().empty());
	LAPILLI_CHECK_EQ(ask(site.port, http::verb::get, "/api/auth/me", {}, "x").result_int(), 400u);
}

LAPILLI_TEST("browser: the inside of a screen needs the person, their role, and a proof") {
	const Site site;
	LAPILLI_CHECK_EQ(part(site.port, "/", "").result_int(), 401u);
	LAPILLI_CHECK_EQ(part(site.port, "/login", alice).result_int(), 404u);
	const auto own = part(site.port, "/profile", alice);
	LAPILLI_CHECK(own.result_int() == 200 && own.body().contains("data-title=\"自分のデータ\""));
	LAPILLI_CHECK_EQ(std::string(own["Cache-Control"]), std::string("no-store"));
	// 画面が無い操作と、管理者だけの画面。
	LAPILLI_CHECK_EQ(part(site.port, "/profile", alice, "do=unknown").result_int(), 400u);
	const auto closed = part(site.port, "/admin/services", alice, "do=register&definition=%7B%7D");
	LAPILLI_CHECK(closed.result_int() == 403 && !closed.body().contains("name=\"definition\""));
	// 大事な操作は、証明が無ければ何もせずに求め、合わない証明は受けない。
	const std::string everywhere = "do=revoke_all";
	const auto unproven = part(site.port, "/devices", alice, everywhere);
	LAPILLI_CHECK_EQ(unproven.result_int(), 428u);
	LAPILLI_CHECK_EQ(Json::parse(unproven.body()).at("action").get<std::string>(), std::string("device_session.revoke_all"));
	LAPILLI_CHECK(part(site.port, "/devices", alice, everywhere, "made-up").result_int() >= 400);
	LAPILLI_CHECK_EQ(part(site.port, "/profile", alice).result_int(), 200u);
}

LAPILLI_TEST("browser: only the signed-in person's UUID, effective role and memberships appear in the identity panel") {
	const Site site;
	auto& db = world().db;
	const auto org = *db.query("INSERT INTO organizations(id,name,slug,created_by) VALUES(gen_random_uuid(),'A & B','self-view',$1) RETURNING id", {bob}).at(0, "id");
	db.query("INSERT INTO organization_members(organization_id,user_id,role) VALUES($1,$2,'owner'),($1,$3,'leader')", {org, bob, alice});
	LAPILLI_CHECK_EQ(part(site.port, "/organizations", "").result_int(), 401u);
	const auto own = part(site.port, "/organizations?userId=" + bob, alice);
	LAPILLI_CHECK(own.result_int() == 200 && own[http::field::cache_control] == "no-store");
	LAPILLI_CHECK(own.body().contains("<code>" + alice + "</code>") && own.body().contains("Cernere での権限　一般"));
	LAPILLI_CHECK(own.body().contains("<code>" + org + "</code>") && own.body().contains("A &amp; B</strong>（リーダー）"));
	LAPILLI_CHECK(!own.body().contains(bob) && !own.body().contains("オーナー") && !own.body().contains("Bearer "));
	const auto other = part(site.port, "/organizations", admin);
	LAPILLI_CHECK(other.body().contains("<code>" + admin + "</code>") && other.body().contains("Cernere での権限　管理者"));
	LAPILLI_CHECK(!other.body().contains(org) && !other.body().contains(alice) && !other.body().contains(bob));
	db.query("DELETE FROM organization_members WHERE organization_id=$1 AND user_id=$2", {org, alice});
	const auto after = part(site.port, "/organizations", alice);
	LAPILLI_CHECK(after.result_int() == 200 && !after.body().contains(org) && after.body().contains("所属している組織はまだありません"));
}

LAPILLI_TEST("browser: people read their own sign-ins, page by page, also while they wait for approval") {
	const Site site;
	auto& w = world();
	const auto add = [&](const std::string& user, const std::string& kind, const std::string& device, int minutes) {
		w.db.query("INSERT INTO security_events(id,user_id,kind,severity,detail,ip,created_at) VALUES(gen_random_uuid(),$1,$2,'normal',jsonb_build_object('device',$3::text),$5,now()-$4::int*interval '1 minute')",
		           {user, kind, device, std::to_string(minutes), minutes == 100 ? std::optional<std::string>("2001:db8::7") : std::nullopt});
	};
	LAPILLI_CHECK(part(site.port, "/login-history", bob).body().contains("ログインの記録はまだありません"));
	for (int i = 0; i < 50; ++i) add(bob, "session.new", "Chrome / Windows", i);
	add(bob, "session.new", "<b>old</b>", 100);
	add(bob, "recovery.completed", "Safari / iPhone", 101);
	add(bob, "session.new", "Unknown device", 102);
	add(bob, "passkey.added", "not a sign-in", 103);
	add(alice, "session.new", "someone else", 104);
	w.db.query("UPDATE users SET access_status='pending' WHERE id=$1", {bob});
	const auto first = part(site.port, "/login-history", bob);
	LAPILLI_CHECK(first.result_int() == 200 && first.body().contains("data-title=\"ログイン履歴\"") && first.body().contains("Chrome / Windows"));
	LAPILLI_CHECK(!first.body().contains("最新に戻る") && !first.body().contains("iPhone"));
	const std::string link = "href=\"/login-history?before=";
	const auto begin = first.body().find(link);
	LAPILLI_CHECK(begin != std::string::npos);
	const auto second = part(site.port, "/login-history?before=" + first.body().substr(begin + link.size(), 36), bob);
	LAPILLI_CHECK(second.result_int() == 200);
	for (const std::string shown : {"&lt;b&gt;old", "Safari / iPhone", ">回復<", "端末不明", "最新に戻る", "IP: 2001:db8::7<", "IP: 記録なし<"}) LAPILLI_CHECK(second.body().contains(shown));
	for (const std::string hidden : {"<b>old", "not a sign-in", "someone else", "前の記録を見る", "Windows"}) LAPILLI_CHECK(!second.body().contains(hidden));
	LAPILLI_CHECK_EQ(part(site.port, "/login-history?before=x", bob).result_int(), 400u);
	LAPILLI_CHECK_EQ(part(site.port, "/login-history", "").result_int(), 401u);
	w.db.query("UPDATE users SET access_status='active' WHERE id=$1", {bob});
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

LAPILLI_TEST("browser: the address kept with a sign-in is the visitor behind the tunnel or nginx, and nothing a visitor can write") {
	using Headers = std::vector<std::pair<std::string, std::string>>;
	app::Config config;
	config.trusted_proxies = {"127.0.0.1", "::1"};
	const auto kept = [&](const std::string& peer, const Headers& headers) {
		app::front::Request request;
		request.remote_address = peer;
		request.headers = headers;
		return app::front::auth_context(config, request).device_ip.value_or("(none)");
	};
	// トンネル (Cloudflare が付ける) も、CloudFront の後ろの nginx (上書きして付ける) も、同じ機械から同じ見出しで届く。
	LAPILLI_CHECK_EQ(kept("127.0.0.1", {{"CF-Connecting-IP", "198.51.100.23"}}), std::string("198.51.100.23"));
	LAPILLI_CHECK_EQ(kept("::1", {{"cf-connecting-ip", "2001:DB8::7"}}), std::string("2001:db8::7"));
	// 利用者が書ける見出しは読まない。
	LAPILLI_CHECK_EQ(kept("127.0.0.1", {{"CF-Connecting-IP", "198.51.100.23"}, {"X-Forwarded-For", "203.0.113.66"}, {"X-Real-IP", "203.0.113.66"}, {"Forwarded", "for=203.0.113.66"}, {"CloudFront-Viewer-Address", "203.0.113.66:1"}}),
	                 std::string("198.51.100.23"));
	// 2 つあるか、無いか、IP でなければ、分からないままにする (中継の 127.0.0.1 を本人の物として残さない)。
	for (const Headers& unclear : std::vector<Headers>{{{"CF-Connecting-IP", "198.51.100.23"}, {"CF-Connecting-IP", "203.0.113.66"}}, {}, {{"X-Forwarded-For", "203.0.113.66"}}, {{"CF-Connecting-IP", "198.51.100.23, 203.0.113.66"}}, {{"CF-Connecting-IP", "<b>"}}}) {
		LAPILLI_CHECK_EQ(kept("127.0.0.1", unclear), std::string("(none)"));
	}
	// 信頼していない相手が名乗っても、つないできた相手のまま。
	LAPILLI_CHECK_EQ(kept("192.0.2.50", {{"CF-Connecting-IP", "198.51.100.23"}}), std::string("192.0.2.50"));
}

LAPILLI_TEST("browser: embedding origins come from the registered services, and screens close when they cannot be read") {
	auto& w = world();
	w.db.query("INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition) VALUES('browser','browser','Browser','browser-client','unused',"
	           R"('{"composite_origins":["https://service.example.test"]}'))");
	{
		const Site site;
		LAPILLI_CHECK_EQ(std::string(ask(site.port, http::verb::get, "/composite/login")["Content-Security-Policy"]),
		                 "frame-ancestors 'self' https://service.example.test" + rest);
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
	auto& config = world().config;
	const auto load = [&](const core::EnvSource& env) { return app::front::load_browser(env, config, app::screens::embedded_files()); };
	LAPILLI_CHECK(load(settings()) != nullptr);
	LAPILLI_CHECK_THROWS_AS(load(settings({{"CERNERE_WEB_PORT", std::to_string(config.listen_port)}})), core::ConfigError);
	LAPILLI_CHECK_THROWS_AS(load(settings({{"CERNERE_OWNER_RECEIVER", "https://127.0.0.1:8443"}})), core::ConfigError);
	LAPILLI_CHECK(load([](const std::string&) { return std::optional<std::string>(); }) == nullptr);
	LAPILLI_CHECK_THROWS_AS(load([](const std::string& key) { return key == "CERNERE_OWNER_RECEIVER" ? std::optional<std::string>("x") : std::nullopt; }), core::ConfigError);
}

} // namespace cr::test

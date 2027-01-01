// Domain: native-live-verification
// サービスの自動接続 (/connect と service-connect の口と operator.*) を、実際の DB と Redis で通す。
#include <thread>

#include "app/browser.hpp"
#include "app/service_connect.hpp"
#include "live_world.hpp"

namespace cr::test {

static const RequireEnv needed{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

World& world() {
	static World made([](World& w) { w.config.connect_domain = "example.test"; });
	return made;
}

namespace {

const std::string host = "cc.example.test";
const std::string verifier = "the-original-value-of-the-challenge-0123456789";
const std::string challenge = lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(verifier));
const std::string key = app::connect::project_key(*app::connect::find_kind("concordia"), host);

Json payload(const std::string& at = host, const std::string& client_id = {}) { return Json{{"service", "concordia"}, {"host", at}, {"codeChallenge", challenge}, {"clientId", client_id}}; }
std::string code_for(const std::string& action, const Json& asked, const std::string& proof = {}) { return world().command(admin, "service_connect", action, asked, proof).at("code").get<std::string>(); }

Reply redeem(const std::string& code, const std::string& with = verifier, const std::string& at = host) {
	world().redis.command({"DEL", "ratelimit:service-connect:127.0.0.1"});
	return request(http::verb::post, "/api/auth/service-connect/redeem", {{"Content-Type", "application/json"}}, Json{{"code", code}, {"codeVerifier", with}, {"host", at}}.dump());
}
int sign_in(const Json& credentials) {
	world().redis.command({"DEL", "ratelimit:login:127.0.0.1"});
	return request(http::verb::post, "/api/auth/login", {{"Content-Type", "application/json"}},
	               Json{{"grant_type", "project_credentials"}, {"client_id", credentials.at("clientId")}, {"client_secret", credentials.at("clientSecret")}}.dump()).status;
}
/** つながったサービスからの要求。 */
Json as_service(const std::string& action, const Json& asked, const std::string& project = key) {
	auto& w = world();
	app::ProjectCommandContext ctx{project, w.db, w.config, w.projects, w.redis, nullptr};
	return w.project_dispatcher.dispatch(ctx, "operator", action, asked);
}
std::string registrations() { return *world().db.query("SELECT count(*) FROM managed_projects WHERE key LIKE 'concordia-%'").rows[0][0]; }
void start_over() {
	world().db.query("DELETE FROM project_definition_history WHERE project_key LIKE 'concordia-%'");
	world().db.query("DELETE FROM managed_projects WHERE key LIKE 'concordia-%'");
}
/** つないで、鍵とログインの番号を受け取る。 */
Json connected() {
	start_over();
	const auto given = redeem(code_for("link", payload()));
	LAPILLI_CHECK_EQ(given.status, 200);
	return given.body;
}
std::string operator_token() {
	const auto given = connected();
	return as_service("login", Json{{"code", given.at("loginCode")}, {"codeVerifier", verifier}}).at("operatorToken").get<std::string>();
}

} // namespace

LAPILLI_TEST("service connect: one press registers the service, hands the key over once and signs in") {
	auto& w = world();
	start_over();
	const auto about = request(http::verb::get, "/api/auth/service-connect/about");
	LAPILLI_CHECK(about.status == 200 && about.body.at("connectUrl") == frontend + "/connect");
	LAPILLI_CHECK_EQ(w.command(admin, "service_connect", "describe", payload()).at("registered"), Json(false));
	const auto code = code_for("link", payload());
	// 番号を出しただけでは、何も登録されない。番号の値も、そのままは残らない。
	LAPILLI_CHECK_EQ(registrations(), std::string("0"));
	const auto kept = w.redis.command({"KEYS", "service-connect:*"}).elements;
	LAPILLI_CHECK(kept.size() == 1 && !kept[0].str.contains(code));
	LAPILLI_CHECK(w.redis.command({"TTL", kept[0].str}).integer <= 60);
	const auto given = redeem(code);
	LAPILLI_CHECK_EQ(given.status, 200);
	LAPILLI_CHECK_EQ(given.body.at("projectKey"), Json(key));
	LAPILLI_CHECK_EQ(registrations(), std::string("1"));
	LAPILLI_CHECK_EQ(*w.db.query("SELECT schema_definition->>'connected_host' FROM managed_projects WHERE key = $1", {key}).rows[0][0], host);
	LAPILLI_CHECK_EQ(sign_in(given.body), 200);
	const auto entered = as_service("login", Json{{"code", given.body.at("loginCode")}, {"codeVerifier", verifier}});
	LAPILLI_CHECK(entered.at("session").at("userId") == admin && entered.at("session").at("role") == "admin");
	LAPILLI_CHECK_EQ(as_service("verify", Json{{"operatorToken", entered.at("operatorToken")}}).at("userId"), Json(admin));
	// 2 回目からは、ログインだけ。登録は増えない。
	const auto client = given.body.at("clientId").get<std::string>();
	LAPILLI_CHECK_EQ(w.command(admin, "service_connect", "describe", payload(host, client)).at("linked"), Json(true));
	const auto again = code_for("login", payload(host, client));
	LAPILLI_CHECK_EQ(redeem(again).status, 401); // ログインの番号では、鍵は出ない (番号は消える)
	const auto third = code_for("login", payload(host, client));
	LAPILLI_CHECK_EQ(as_service("login", Json{{"code", third}, {"codeVerifier", verifier}}).at("session").at("userId"), Json(admin));
	LAPILLI_CHECK_EQ(registrations(), std::string("1"));
	// 監査の記録に、番号も鍵も残らない。
	for (const auto& secret : {code, third, given.body.at("clientSecret").get<std::string>()}) {
		LAPILLI_CHECK_EQ(*w.db.query("SELECT count(*) FROM operation_logs WHERE params::text LIKE '%' || $1 || '%'", {secret}).rows[0][0], std::string("0"));
	}
}

LAPILLI_TEST("service connect: a code works once, for its own host and browser, and only for an administrator") {
	auto& w = world();
	start_over();
	for (const auto& person : {alice, bob}) LAPILLI_CHECK(refusal([&] { w.command(person, "service_connect", "link", payload()); }).starts_with("403"));
	LAPILLI_CHECK(refusal([&] { w.command(admin, "service_connect", "link", payload("cc.evil.test")); }).starts_with("400"));
	LAPILLI_CHECK(refusal([&] { w.command(admin, "service_connect", "link", payload("id.example.test")); }).starts_with("400"));
	LAPILLI_CHECK_EQ(redeem(code_for("link", payload()), "another-original-value-of-the-challenge-01234").status, 401);
	LAPILLI_CHECK_EQ(redeem(code_for("link", payload()), verifier, "other.example.test").status, 401);
	LAPILLI_CHECK_EQ(redeem("scc_" + std::string(43, 'A')).status, 401);
	LAPILLI_CHECK_EQ(redeem("").status, 401);
	LAPILLI_CHECK_EQ(registrations(), std::string("0"));
	// 合わない試みで、番号は消えている。
	const auto code = code_for("link", payload());
	LAPILLI_CHECK_EQ(redeem(code, "another-original-value-of-the-challenge-01234").status, 401);
	LAPILLI_CHECK_EQ(redeem(code).status, 401);
	// 押してから鍵を受け取るまでの間に管理者でなくなれば、登録しない。
	const auto late = code_for("link", payload());
	w.db.query("UPDATE users SET role = 'general' WHERE id = $1", {admin});
	LAPILLI_CHECK_EQ(redeem(late).status, 403);
	w.db.query("UPDATE users SET role = 'admin' WHERE id = $1", {admin});
	LAPILLI_CHECK_EQ(registrations(), std::string("0"));
	// 同じときに 2 つ来ても、登録は 1 つ。
	const auto one = code_for("link", payload()), two = code_for("link", payload());
	int first = 0, second = 0;
	{
		std::jthread a([&] { first = redeem(one).status; });
		std::jthread b([&] { second = redeem(two).status; });
	}
	LAPILLI_CHECK((first == 200) != (second == 200) && first + second == 200 + 409);
	LAPILLI_CHECK_EQ(registrations(), std::string("1"));
	LAPILLI_CHECK_EQ(redeem(one).status, 401);
}

LAPILLI_TEST("service connect: connecting again replaces the key, needs the passkey, and keeps one registration") {
	auto& w = world();
	const auto before = connected();
	LAPILLI_CHECK(refusal([&] { w.command(admin, "service_connect", "link", payload()); }).starts_with("409"));
	LAPILLI_CHECK(refusal([&] { w.command(admin, "service_connect", "login", payload(host, "someone-else")); }).starts_with("409"));
	LAPILLI_CHECK(refusal([&] { w.command(admin, "service_connect", "relink", payload()); }) != "ok");
	LAPILLI_CHECK(refusal([&] { w.command(admin, "service_connect", "relink", payload(), "other.example.test"); }) != "ok");
	LAPILLI_CHECK_EQ(sign_in(before), 200); // 断られた試みでは、前の鍵は生きている
	const auto after = redeem(code_for("relink", payload(), host));
	LAPILLI_CHECK_EQ(after.status, 200);
	LAPILLI_CHECK_EQ(after.body.at("clientId"), before.at("clientId"));
	LAPILLI_CHECK_EQ(sign_in(before), 401);
	LAPILLI_CHECK_EQ(sign_in(after.body), 200);
	LAPILLI_CHECK_EQ(registrations(), std::string("1"));
	// 管理者が登録を止めたあとにつなぐと、同じ登録を、新しい鍵で戻す。
	w.command(admin, "managed_project", "delete", Json{{"key", key}}, key);
	LAPILLI_CHECK_EQ(sign_in(after.body), 401);
	LAPILLI_CHECK_EQ(w.command(admin, "service_connect", "describe", payload(host, after.body.at("clientId").get<std::string>())), Json({{"registered", false}, {"linked", false}}));
	const auto back = redeem(code_for("link", payload()));
	LAPILLI_CHECK_EQ(back.status, 200);
	LAPILLI_CHECK_EQ(sign_in(after.body), 401);
	LAPILLI_CHECK_EQ(sign_in(back.body), 200);
	LAPILLI_CHECK_EQ(registrations(), std::string("1"));
	// 同じ鍵の名前を、別の使い方で先に登録していれば、奪わない。
	start_over();
	w.command(admin, "managed_project", "register", Json{{"project", {{"key", key}, {"name", "Something else"}}}});
	LAPILLI_CHECK(refusal([&] { w.command(admin, "service_connect", "link", payload()); }).starts_with("409"));
	LAPILLI_CHECK(refusal([&] { w.command(admin, "service_connect", "relink", payload(), host); }).starts_with("409"));
}

LAPILLI_TEST("operator session: it ends as soon as the person, the registration or the login changes") {
	auto& w = world();
	const auto refused = [](const std::string& token) { return refusal([&] { as_service("verify", Json{{"operatorToken", token}}); }); };
	auto token = operator_token();
	LAPILLI_CHECK_EQ(refused(token), std::string("ok"));
	w.db.query("UPDATE users SET role = 'general' WHERE id = $1", {admin});
	LAPILLI_CHECK(refused(token).starts_with("403"));
	w.db.query("UPDATE users SET role = 'admin', access_status = 'locked' WHERE id = $1", {admin});
	LAPILLI_CHECK(refused(token) != "ok");
	w.db.query("UPDATE users SET access_status = 'active' WHERE id = $1", {admin});
	LAPILLI_CHECK_EQ(refused(token), std::string("ok"));
	w.db.query("UPDATE users SET auth_epoch = auth_epoch + 1 WHERE id = $1", {admin});
	LAPILLI_CHECK(refused(token).starts_with("401"));
	token = operator_token();
	as_service("logout", Json{{"operatorToken", token}});
	LAPILLI_CHECK(refused(token).starts_with("401"));
	token = operator_token();
	w.db.query("UPDATE managed_projects SET is_active = false WHERE key = $1", {key});
	LAPILLI_CHECK(refused(token).starts_with("403"));
	// ほかのサービスは、この人の token も番号も使えない。
	const auto given = connected();
	w.command(admin, "managed_project", "register", Json{{"project", {{"key", "concordia-other"}, {"name", "Other"}}}});
	LAPILLI_CHECK(refusal([&] { as_service("login", Json{{"code", given.at("loginCode")}, {"codeVerifier", verifier}}, "concordia-other"); }).starts_with("401"));
	token = operator_token();
	w.command(admin, "managed_project", "register", Json{{"project", {{"key", "concordia-other"}, {"name", "Other"}}}, {"connected_host", "other.example.test"}});
	LAPILLI_CHECK(refusal([&] { as_service("verify", Json{{"operatorToken", token}}, "concordia-other"); }).starts_with("401"));
	// 手で登録したサービスは、自分でつながったことにできない。
	w.db.query("UPDATE managed_projects SET schema_definition = schema_definition - 'connected_host' WHERE key = 'concordia-other'");
	app::ProjectCommandContext ctx{"concordia-other", w.db, w.config, w.projects, w.redis, nullptr};
	w.project_dispatcher.dispatch(ctx, "managed_project", "update_schema", Json{{"connected_host", "other.example.test"}});
	LAPILLI_CHECK(!w.db.query("SELECT schema_definition ? 'connected_host' FROM managed_projects WHERE key = 'concordia-other'").rows[0][0]->starts_with("t"));
}

LAPILLI_TEST("service connect screen: who sees it, what it shows, and where it sends the browser") {
	auto& w = world();
	start_over();
	app::WsServer server(app::ServerDeps{w.config, w.db, w.redis, *w.sessions, *w.dispatcher, w.registry, w.projects, w.project_dispatcher, nullptr, &w.external, nullptr, w.chains.get()});
	server.listen("127.0.0.1", 0);
	const auto port = server.listen_browser("127.0.0.1", 0, app::front::load_browser([](const std::string& name) { return name == "CERNERE_WEB_PORT" ? std::optional<std::string>("1") : std::nullopt; }, w.config, app::screens::embedded_files()));
	server.start();
	const auto ask = [&](http::verb verb, const std::string& target, const std::string& person = {}, const std::string& form = {}) {
		asio::io_context io;
		tcp::socket socket(io);
		socket.connect({asio::ip::make_address("127.0.0.1"), port});
		http::request<http::string_body> sent{verb, target, 11};
		sent.set(http::field::host, "id.example.test");
		if (!person.empty()) sent.set(http::field::authorization, "Bearer " + w.token_for(person));
		sent.set(http::field::content_type, "application/x-www-form-urlencoded");
		sent.body() = form;
		if (verb == http::verb::post) sent.prepare_payload();
		http::write(socket, sent);
		beast::flat_buffer buffer;
		http::response<http::string_body> answer;
		http::read(socket, buffer, answer);
		return answer;
	};
	const std::string state(43, 's');
	const auto at = [&](const std::string& name, const std::string& more = {}) { return "?service=concordia&host=" + name + "&state=" + state + "&code_challenge=" + challenge + more; };
	// ほかのサイトの枠の中では開けない。
	LAPILLI_CHECK(std::string(ask(http::verb::get, "/connect" + at(host))["Content-Security-Policy"]).starts_with("frame-ancestors 'none'"));
	LAPILLI_CHECK_EQ(ask(http::verb::post, "/screen/connect" + at(host)).result_int(), 401u);
	const auto general = ask(http::verb::post, "/screen/connect" + at(host), alice, "do=link");
	LAPILLI_CHECK(general.result_int() == 403 && general.body().contains("管理者だけが使えます。") && !general.body().contains("value=\"link\""));
	for (const auto& broken : {at("cc.evil.test"), at("id.example.test"), std::string("?service=other&host=") + host, "?service=concordia&host=" + host + "&state=short&code_challenge=" + challenge, at(host).substr(0, at(host).size() - 1)}) {
		const auto answer = ask(http::verb::post, "/screen/connect" + broken, admin, "do=deny");
		LAPILLI_CHECK(answer.result_int() == 400 && !answer.body().contains("\"go\""));
	}
	const auto shown = ask(http::verb::post, "/screen/connect" + at(host), admin);
	LAPILLI_CHECK(shown.result_int() == 200 && shown.body().contains(host) && shown.body().contains("value=\"link\"") && !shown.body().contains("data-now"));
	LAPILLI_CHECK_EQ(Json::parse(ask(http::verb::post, "/screen/connect" + at(host), admin, "do=deny").body()).at("go"), Json("https://" + host + "/auth/cernere/callback?error=denied&state=" + state));
	const auto sent = Json::parse(ask(http::verb::post, "/screen/connect" + at(host), admin, "do=link").body()).at("go").get<std::string>();
	LAPILLI_CHECK(sent.starts_with("https://" + host + "/auth/cernere/callback?first=1&code=scc_") && sent.ends_with("&state=" + state));
	const auto given = redeem(sent.substr(sent.find("scc_"), 47));
	LAPILLI_CHECK_EQ(given.status, 200);
	// つながったあとは、押さずに戻る。
	const auto known = at(host, "&client_id=" + given.body.at("clientId").get<std::string>());
	const auto passing = ask(http::verb::post, "/screen/connect" + known, admin);
	LAPILLI_CHECK(passing.body().contains("data-now") && !passing.body().contains("value=\"link\""));
	LAPILLI_CHECK(Json::parse(ask(http::verb::post, "/screen/connect" + known, admin, "do=approve").body()).at("go").get<std::string>().starts_with("https://" + host + "/auth/cernere/callback?code=scc_"));
	// 鍵をなくしたサービスには、押しただけでは渡さない。
	LAPILLI_CHECK(ask(http::verb::post, "/screen/connect" + at(host), admin).body().contains("value=\"relink\""));
	const auto proof = ask(http::verb::post, "/screen/connect" + at(host), admin, "do=relink");
	LAPILLI_CHECK(proof.result_int() == 428 && Json::parse(proof.body()) == Json({{"action", "service_connect.relink"}, {"resource", host}}));
	// 画面が求める証明を、パスキーの口が出せる。
	w.db.query("INSERT INTO passkeys (id, user_id, credential_id, public_key) VALUES (gen_random_uuid(), $1, 'connect-passkey', '\\x00') ON CONFLICT DO NOTHING", {admin});
	const auto begun = request(http::verb::post, "/api/auth/action/begin", {{"Content-Type", "application/json"}, {"Authorization", "Bearer " + w.token_for(admin)}}, proof.body());
	LAPILLI_CHECK_EQ(begun.status, 200);
	server.stop();
}

LAPILLI_TEST("service connect: without a domain it is off") {
	auto& config = world().config;
	config.connect_domain.clear();
	LAPILLI_CHECK_EQ(request(http::verb::get, "/api/auth/service-connect/about").status, 404);
	LAPILLI_CHECK(refusal([] { world().command(admin, "service_connect", "link", payload()); }).starts_with("400"));
	config.connect_domain = "example.test";
}

} // namespace cr::test

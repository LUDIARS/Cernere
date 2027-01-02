// Domain: native-live-verification
// サービスの自動接続 (/connect と service-connect の口と operator.*) を、実際の DB と Redis で通す。
#include <barrier>
#include <future>
#include <thread>
#include <boost/beast/websocket.hpp>

#include "app/browser.hpp"
#include "app/service_connect.hpp"
#include "live_world.hpp"

namespace cr::test {

static const RequireEnv needed{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

World& world() {
	static World made([](World& w) {
		w.config.connect_domain = "example.test";
		w.config.oidc_issuer = frontend;
		w.config.connect_owner = app::Config::ConnectOwner{frontend, admin, "personal", "cc.example.test"};
	});
	return made;
}

namespace {

const std::string host = "cc.example.test";
const std::string verifier = "the-original-value-of-the-challenge-0123456789";
const std::string challenge = lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(verifier));
const std::string key = app::connect::project_key(*app::connect::find_kind("concordia"), host);

Json payload(const std::string& at = host, const std::string& client_id = {}) { return Json{{"service", "concordia"}, {"host", at}, {"codeChallenge", challenge}, {"clientId", client_id}}; }
// 合成の本人確認記録を使う。WebAuthn の検証自体は live_http と core_webauthn で行う。
std::string fixture_access(std::int64_t lifetime = 900, const std::string& person = admin) {
	auto& w = world();
	const auto now = core::now_ms() / 1000;
	auto claims = app::verify_user_token(w.db, w.config, w.token_for(person), now);
	claims["authentication"] = Json{{"authTime", now - 10}, {"authTimeMs", (now - 10) * 1000},
	                                {"revision", claims.at("mfaRevision")}, {"amr", Json::array({"pop", "mfa"})}};
	return core::jwt::sign_hs256(claims, w.config.jwt_secret, now, lifetime);
}

std::string code_for(const std::string& action, const Json& asked, const std::string& proof = {}, std::int64_t lifetime = 900, const std::string& person = admin) {
	auto& w = world();
	const auto id = "session-" + person;
	w.sessions->put_session(id, person, core::now_ms() + 600'000, fixture_access(lifetime, person));
	app::UserFullState state;
	state.user_id = person;
	state.session_id = id;
	w.sessions->set_user_state(state);
	const auto evidence = proof.empty() ? "" : app::issue_action_proof(w.redis, {person, "ws:" + id, "service_connect." + action, proof}).at("proof").get<std::string>();
	return w.dispatcher->dispatch(person, id, "service_connect", action, asked, evidence).at("code").get<std::string>();
}

Reply redeem(const std::string& code, const std::string& with = verifier, const std::string& at = host) {
	world().redis.command({"DEL", "ratelimit:service-connect:127.0.0.1"});
	return request(http::verb::post, "/api/auth/service-connect/redeem", {{"Content-Type", "application/json"}}, Json{{"code", code}, {"codeVerifier", with}, {"host", at}}.dump());
}
Reply project_login(const Json& credentials) {
	world().redis.command({"DEL", "ratelimit:login:127.0.0.1"});
	return request(http::verb::post, "/api/auth/login", {{"Content-Type", "application/json"}},
	               Json{{"grant_type", "project_credentials"}, {"client_id", credentials.at("clientId")}, {"client_secret", credentials.at("clientSecret")}}.dump());
}
int sign_in(const Json& credentials) { return project_login(credentials).status; }

class OperatorSocket {
	asio::io_context io;
	beast::websocket::stream<tcp::socket> socket{io};

public:
	explicit OperatorSocket(const Json& service) {
		const auto login = project_login(service);
		LAPILLI_CHECK_EQ(login.status, 200);
		socket.next_layer().connect({asio::ip::make_address("127.0.0.1"), world().port});
		socket.set_option(beast::websocket::stream_base::decorator([&](beast::websocket::request_type& req) {
			req.set(http::field::sec_websocket_protocol, "bearer, " + login.body.at("accessToken").get<std::string>());
		}));
		socket.handshake("127.0.0.1", "/ws/project");
	}
	Json ask(const std::string& action, const Json& body) {
		socket.write(asio::buffer(Json{{"type", "module_request"}, {"module", "operator"}, {"action", action}, {"payload", body}, {"request_id", 1}}.dump()));
		while (true) {
			beast::flat_buffer buffer;
			socket.read(buffer);
			const auto msg = lapilli::json::parse(beast::buffers_to_string(buffer.data()));
			if (!msg.contains("request_id")) continue;
			if (msg.at("type") == "module_response") return msg.at("payload");
			LAPILLI_CHECK(msg.at("type") == "error" && msg.at("error").at("retryable") == false);
			return nullptr;
		}
	}
};

/** つながったサービスからの要求。 */
Json as_service(const std::string& action, const Json& asked, const std::string& project = key) {
	auto& w = world();
	const auto row = w.db.query("SELECT client_id,credential_generation FROM managed_projects WHERE key=$1", {project});
	const app::ProjectClaims caller{*row.rows.at(0)[0], project, core::require_integer<std::int64_t>(*row.rows[0][1]), core::now_ms()/1000 + 60};
	app::ProjectCommandContext ctx{project, w.db, w.config, w.projects, w.redis, nullptr, &caller};
	return w.project_dispatcher.dispatch(ctx, "operator", action, asked);
}
std::string registrations() { return *world().db.query("SELECT count(*) FROM managed_projects WHERE key LIKE 'concordia-%'").rows[0][0]; }
void start_over() {
	world().db.query("DELETE FROM project_definition_history WHERE project_key LIKE 'concordia-%'");
	world().db.query("DELETE FROM managed_projects WHERE key LIKE 'concordia-%'");
	world().db.query("DELETE FROM concordia_registration_reservation");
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

// 隔離 DB のみ。ユーザーはこの fixture の作成時から管理者。実際の権限変更は正規コマンドで行う。
std::string fixture_admin() {
	const auto id = app::random_uuid();
	world().db.query("INSERT INTO users(id,login,display_name,role,access_status) VALUES($1,$2,$2,'admin','active')", {id, id});
	return id;
}

std::string generation() {
	return *world().db.query("SELECT credential_generation FROM managed_projects WHERE key=$1", {key}).rows.at(0)[0];
}

// 同じ登録行で処理が実際に待っている間に次の操作を行う。時間差だけに頼らない。
bool blocked(io::Database& tx, int count) {
	for (int n = 0; n < 250; ++n) {
		const auto rows = tx.query("SELECT count(DISTINCT pid) FROM pg_locks WHERE NOT granted AND "
		                           "(locktype='transactionid' OR (locktype='tuple' AND relation='managed_projects'::regclass))");
		if (*rows.rows[0][0] == std::to_string(count)) return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	return false;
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
	const Json generic{{"project", {{"key", key}, {"name", "Something else"}}}};
	LAPILLI_CHECK(refusal([&] { w.command(admin, "managed_project", "register", generic); }).starts_with("403"));
	const auto pin = w.config.connect_owner;
	w.config.connect_owner.reset();
	LAPILLI_CHECK(refusal([&] { w.command(admin, "managed_project", "register", generic); }).starts_with("403"));
	w.config.connect_owner = pin;
	LAPILLI_CHECK(registrations() == "0");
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
	LAPILLI_CHECK(refused(token).starts_with("401")); // 役割を戻しても古いセッションを復活させない。
	token = operator_token();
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
	LAPILLI_CHECK(refusal([&] {
		w.command(admin, "managed_project", "register", Json{{"project", {{"key", "concordia-other"}, {"name", "Other"}}}, {"connected_host", "other.example.test"}});
	}).starts_with("403"));
	w.command(admin, "managed_project", "register", Json{{"project", {{"key", "concordia-other"}, {"name", "Other"}}}});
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
		if (!person.empty()) sent.set(http::field::authorization, "Bearer " + fixture_access(900, person));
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
	const auto another_admin = ask(http::verb::post, "/screen/connect" + at(host), fixture_admin(), "do=link");
	LAPILLI_CHECK(another_admin.result_int() == 403 && !another_admin.body().contains("scc_") && registrations() == "0");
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
	OperatorSocket service(given.body);
	const auto login = service.ask("login", Json{{"code", given.body.at("loginCode")}, {"codeVerifier", verifier}});
	const Json check{{"operatorToken", login.at("operatorToken")}};
	const auto identity = service.ask("verify", check);
	LAPILLI_CHECK(identity == login.at("session") && identity.at("issuer") == frontend && identity.at("userId") == admin);
	LAPILLI_CHECK(identity.at("tenantKind") == "personal" && identity.at("tenantId") == admin && identity.at("membershipRole").is_null());
	LAPILLI_CHECK(identity.at("scope") == "operator:identity" && identity.at("authExpiresAt") == identity.at("expiresAt"));
	LAPILLI_CHECK(identity.at("authExpiresAt").get<long long>() - identity.at("authTime").get<long long>() == 910);
	LAPILLI_CHECK(!identity.contains("source") && !identity.contains("deviceId") && !identity.contains("sessionId"));
	LAPILLI_CHECK(service.ask("logout", check).at("revoked") == true && service.ask("verify", check).is_null());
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

LAPILLI_TEST("operator identity: explicit tenant, current membership and role, no self-asserted scope") {
	auto& w = world();
	const auto service = connected();
	const auto client = service.at("clientId").get<std::string>();
	OperatorSocket socket(service);
	const auto manager = fixture_admin();
	const auto create = [&] {
		return w.command(manager, "organization", "create", Json{{"name", "Fixture"}, {"slug", app::random_uuid()}}).at("id").get<std::string>();
	};
	const auto org1 = create(), org2 = create();
	const auto pin = [&](const std::string& org) {
		w.command(admin, "managed_project", "update_schema", Json{{"key", key}, {"operator_tenant", org}}, key);
	};
	const auto join = [&](const std::string& org, const std::string& role) {
		w.command(manager, "member", "add", Json{{"organizationId", org}, {"userId", admin}, {"role", role}});
	};
	const auto issue = [&] { return code_for("login", payload(host, client)); };
	const auto exchange = [&](const std::string& code) {
		return socket.ask("login", Json{{"code", code}, {"codeVerifier", verifier}, {"tenantId", org2}, {"userId", alice},
		                                {"issuer", "https://other.example.test"}, {"scope", "admin"}});
	};
	const auto revoked = [&](const Json& login) { return socket.ask("verify", Json{{"operatorToken", login.at("operatorToken")}}).is_null(); };
	pin(org1);
	LAPILLI_CHECK(refusal(issue).starts_with("401")); // 無所属で組織の資格は出ない
	join(org1, "owner");
	join(org2, "member");
	app::ProjectCommandContext ctx{key, w.db, w.config, w.projects, w.redis, nullptr};
	w.project_dispatcher.dispatch(ctx, "managed_project", "update_schema", Json{{"operator_tenant", org2}});
	const auto first = exchange(issue());
	const auto facts = first.at("session");
	LAPILLI_CHECK(facts.at("tenantKind") == "organization" && facts.at("tenantId") == org1 && facts.at("membershipRole") == "owner");
	LAPILLI_CHECK(facts.at("issuer") == frontend && facts.at("userId") == admin && facts.at("scope") == "operator:identity");
	const auto pending = issue();
	pin(org2);
	LAPILLI_CHECK(revoked(first) && exchange(pending).is_null());
	const auto second = exchange(issue());
	const auto other = second.at("session");
	LAPILLI_CHECK(other.at("tenantId") == org2 && other.at("membershipRole") == "member" && other.at("userId") == admin);
	LAPILLI_CHECK(other.at("revocationGeneration") != facts.at("revocationGeneration"));
	const auto version = [&] {
		return *w.db.query("SELECT xmin::text FROM organization_members WHERE user_id=$1 AND organization_id=$2", {admin, org2}).rows.at(0)[0];
	};
	auto previous = version();
	for (const auto& role : {"admin", "member"}) {
		w.command(manager, "member", "update_role", Json{{"organizationId", org2}, {"userId", admin}, {"role", role}}, org2 + ":" + admin);
		LAPILLI_CHECK(previous != version() && revoked(second));
		previous = version();
	}
	const auto third = exchange(issue());
	w.command(manager, "member", "remove", Json{{"organizationId", org2}, {"userId", admin}}, org2 + ":" + admin);
	LAPILLI_CHECK(revoked(third) && refusal(issue).starts_with("401"));
	join(org2, "member");
	LAPILLI_CHECK(previous != version() && revoked(third));
	pin(org1);
	LAPILLI_CHECK(revoked(first));
}

LAPILLI_TEST("operator identity: registration rotation revokes outstanding codes and sessions, old facts stay closed") {
	auto& w = world();
	const auto before = connected();
	const auto client = before.at("clientId").get<std::string>();
	const auto prior = as_service("login", Json{{"code", before.at("loginCode")}, {"codeVerifier", verifier}});
	const auto old = code_for("login", payload(host, client));
	const auto stale = code_for("relink", payload(), host);
	const auto after = redeem(code_for("relink", payload(), host));
	LAPILLI_CHECK_EQ(after.status, 200);
	LAPILLI_CHECK_EQ(redeem(stale).status, 401);
	OperatorSocket socket(after.body);
	const auto login = [&](const Json& code) { return socket.ask("login", Json{{"code", code}, {"codeVerifier", verifier}}); };
	const auto check = [&](const Json& entry) { return socket.ask("verify", Json{{"operatorToken", entry.at("operatorToken")}}); };
	LAPILLI_CHECK(login(old).is_null() && check(prior).is_null());
	const auto current = login(after.body.at("loginCode"));
	LAPILLI_CHECK(check(current).at("credentialGeneration") == 1);
	w.db.query("UPDATE users SET mfa_revision=mfa_revision+1 WHERE id=$1", {admin});
	LAPILLI_CHECK(check(current).is_null());
	const auto entry = login(code_for("login", payload(host, client)));
	const auto stored = "operator-session:" + lapilli::crypto::sha256_hex(entry.at("operatorToken").get<std::string>());
	auto incomplete = Json::parse(*w.redis.get(stored));
	incomplete.at("binding").erase("issuer");
	w.redis.set_ex(stored, incomplete.dump(), 60);
	LAPILLI_CHECK(check(entry).is_null());
	w.db.query("UPDATE managed_projects SET schema_definition=schema_definition-'operator_tenant' WHERE key=$1", {key});
	LAPILLI_CHECK(refusal([&] { code_for("login", payload(host, client)); }).starts_with("401"));
}

LAPILLI_TEST("operator identity: authentication evidence, trusted issuer and original expiry are mandatory") {
	auto& w = world();
	const auto service = connected();
	const auto asked = payload(host, service.at("clientId").get<std::string>());
	LAPILLI_CHECK(refusal([&] { w.command(admin, "service_connect", "login", asked); }).starts_with("401"));
	w.config.oidc_issuer.clear();
	LAPILLI_CHECK(refusal([&] { code_for("login", asked); }).starts_with("401"));
	w.config.oidc_issuer = frontend;
	OperatorSocket socket(service);
	const auto login = [&](const std::string& code) { return socket.ask("login", Json{{"code", code}, {"codeVerifier", verifier}}); };
	const auto entry = login(code_for("login", asked, {}, 3));
	const Json check{{"operatorToken", entry.at("operatorToken")}};
	const auto pending = code_for("login", asked, {}, 3);
	LAPILLI_CHECK(!socket.ask("verify", check).is_null());
	std::this_thread::sleep_for(std::chrono::seconds(4));
	LAPILLI_CHECK(socket.ask("verify", check).is_null() && login(pending).is_null());
}

LAPILLI_TEST("operator atomic: simultaneous exchange of one login code yields one live session") {
	const auto service = connected();
	OperatorSocket first(service), second(service);
	const Json body{{"code", service.at("loginCode")}, {"codeVerifier", verifier}};
	std::barrier gate(2);
	auto a = std::async(std::launch::async, [&] { gate.arrive_and_wait(); return first.ask("login", body); });
	gate.arrive_and_wait();
	const auto b = second.ask("login", body), result = a.get();
	LAPILLI_CHECK(result.is_null() != b.is_null());
	const auto& winner = result.is_null() ? b : result;
	LAPILLI_CHECK(first.ask("verify", Json{{"operatorToken", winner.at("operatorToken")}}) == winner.at("session"));
	LAPILLI_CHECK(second.ask("login", body).is_null());
}

LAPILLI_TEST("operator atomic: two authorized relinks overlap, one rotation, only committed key works") {
	auto& w = world();
	const auto service = connected();
	const auto a = code_for("relink", payload(), host), b = code_for("relink", payload(), host);
	std::future<Reply> first, second;
	bool overlapping = false;
	w.db.transaction([&](io::Database& tx) {
		tx.query("SELECT key FROM managed_projects WHERE key=$1 FOR UPDATE", {key});
		first = std::async(std::launch::async, [&] { return redeem(a); });
		second = std::async(std::launch::async, [&] { return redeem(b); });
		overlapping = blocked(tx, 2);
	});
	const auto left = first.get(), right = second.get();
	LAPILLI_CHECK(overlapping && ((left.status == 200 && right.status == 409) || (left.status == 409 && right.status == 200)));
	const auto& winner = left.status == 200 ? left.body : right.body;
	LAPILLI_CHECK(generation() == "1" && sign_in(service) == 401 && sign_in(winner) == 200);
	OperatorSocket socket(winner);
	const auto login = socket.ask("login", Json{{"code", winner.at("loginCode")}, {"codeVerifier", verifier}});
	const Json check{{"operatorToken", login.at("operatorToken")}};
	const app::ProjectClaims old{service.at("clientId").get<std::string>(), key, 0, core::now_ms()/1000 + 60};
	app::ProjectCommandContext ctx{key, w.db, w.config, w.projects, w.redis, nullptr, &old};
	const auto rejected = [&] { return refusal([&] { w.project_dispatcher.dispatch(ctx, "operator", "verify", check); }); };
	LAPILLI_CHECK(rejected().starts_with("401"));
	ctx.verified_project = nullptr;
	LAPILLI_CHECK(rejected().starts_with("401"));
	LAPILLI_CHECK(socket.ask("verify", check).at("credentialGeneration") == 1);
}

LAPILLI_TEST("operator atomic: interrupted commit rolls back rotation and staged login code") {
	auto& w = world();
	const auto service = connected();
	OperatorSocket socket(service);
	const auto login = socket.ask("login", Json{{"code", service.at("loginCode")}, {"codeVerifier", verifier}});
	const auto count = [&] { return w.redis.command({"KEYS", "service-connect:*"}).elements.size(); };
	const auto before = count();
	const auto code = code_for("relink", payload(), host);
	// この DB だけで COMMIT 時に拒否し、更新の途中ではなく最終確認後の取り消しを検証する。
	w.db.exec_script("CREATE FUNCTION fixture_abort() RETURNS trigger LANGUAGE plpgsql AS $$ BEGIN "
	                 "RAISE EXCEPTION 'fixture commit interrupted'; END $$; "
	                 "CREATE CONSTRAINT TRIGGER fixture_abort AFTER UPDATE ON managed_projects "
	                 "DEFERRABLE INITIALLY DEFERRED FOR EACH ROW EXECUTE FUNCTION fixture_abort()");
	const auto failed = redeem(code);
	w.db.exec_script("DROP TRIGGER fixture_abort ON managed_projects; DROP FUNCTION fixture_abort()");
	LAPILLI_CHECK(failed.status >= 500 && !failed.body.contains("clientSecret") && !failed.body.contains("loginCode"));
	LAPILLI_CHECK(count() == before && generation() == "0" && sign_in(service) == 200 && redeem(code).status == 401);
	LAPILLI_CHECK(socket.ask("verify", Json{{"operatorToken", login.at("operatorToken")}}).at("credentialGeneration") == 0);
}

LAPILLI_TEST("operator atomic: a lock and unlock during verification permanently invalidate the old grants") {
	auto& w = world();
	const auto manager = fixture_admin();
	const auto service = connected();
	OperatorSocket socket(service);
	const auto login = socket.ask("login", Json{{"code", service.at("loginCode")}, {"codeVerifier", verifier}});
	const Json check{{"operatorToken", login.at("operatorToken")}};
	const auto stale = code_for("relink", payload(), host);
	const auto rev = core::require_integer<std::int64_t>(w.column(admin, "access_revision"));
	const auto decide = [&](const std::string& choice, std::int64_t expected) {
		const Json body{{"userId", admin}, {"decision", choice}, {"expectedRevision", expected}, {"reasonCode", "fixture"}};
		return w.command(manager, "user_access", "decide", body, admin).at("revision").get<std::int64_t>();
	};
	std::future<Json> pending;
	w.db.transaction([&](io::Database& tx) {
		tx.query("SELECT key FROM managed_projects WHERE key=$1 FOR UPDATE", {key});
		pending = std::async(std::launch::async, [&] { return socket.ask("verify", check); });
		LAPILLI_CHECK(blocked(tx, 1));
		LAPILLI_CHECK(decide("lock", rev) == rev + 1);
		LAPILLI_CHECK(decide("unlock", rev + 1) == rev + 2);
	});
	LAPILLI_CHECK(pending.get().is_null() && socket.ask("verify", check).is_null());
	LAPILLI_CHECK(redeem(stale).status == 401 && generation() == "0" && sign_in(service) == 200);
	const auto code = code_for("login", payload(host, service.at("clientId").get<std::string>()));
	const auto fresh = socket.ask("login", Json{{"code", code}, {"codeVerifier", verifier}});
	LAPILLI_CHECK(fresh.at("session").at("authEpoch").get<long long>() == login.at("session").at("authEpoch").get<long long>() + 2);
}

LAPILLI_TEST("operator atomic: expiry while a relink waits for the registration leaves its key alone") {
	auto& w = world();
	const auto service = connected();
	const auto late = code_for("relink", payload(), host, 2);
	std::future<Reply> pending;
	w.db.transaction([&](io::Database& tx) {
		tx.query("SELECT key FROM managed_projects WHERE key=$1 FOR UPDATE", {key});
		pending = std::async(std::launch::async, [&] { return redeem(late); });
		LAPILLI_CHECK(blocked(tx, 1));
		std::this_thread::sleep_for(std::chrono::seconds(2));
	});
	LAPILLI_CHECK(pending.get().status == 401 && generation() == "0" && sign_in(service) == 200);
}

LAPILLI_TEST("service connect owner pin: only the chosen active administrator can create and replay cannot rotate") {
	auto& w = world();
	start_over();
	const auto pin = *w.config.connect_owner;
	const auto other = fixture_admin();
	LAPILLI_CHECK(refusal([&] { code_for("link", payload(), {}, 900, other); }).starts_with("403"));
	LAPILLI_CHECK(refusal([&] { code_for("link", payload("other.example.test")); }).starts_with("403"));
	w.config.connect_owner.reset();
	LAPILLI_CHECK(refusal([&] { code_for("link", payload()); }).starts_with("403"));
	w.config.connect_owner = pin;

	// Credentials issued under an earlier isolated policy cannot compete after a policy change.
	w.config.connect_owner->user = other;
	const auto obsolete = code_for("link", payload(), {}, 900, other);
	w.config.connect_owner = pin;
	const auto current = code_for("link", payload());
	std::barrier gate(2);
	auto denied = std::async(std::launch::async, [&] { gate.arrive_and_wait(); return redeem(obsolete); });
	gate.arrive_and_wait();
	const auto approved = redeem(current);
	const auto rejected = denied.get();
	LAPILLI_CHECK(rejected.status == 403 && !rejected.body.contains("clientSecret") && !rejected.body.contains("loginCode"));
	LAPILLI_CHECK(approved.status == 200 && registrations() == "1" && generation() == "0");
	LAPILLI_CHECK(redeem(current).status == 401 && redeem(obsolete).status == 401 && generation() == "0");
	LAPILLI_CHECK(sign_in(approved.body) == 200);
	LAPILLI_CHECK(refusal([&] { code_for("relink", payload(), host, 900, other); }).starts_with("403"));
	// A service operator retains the existing identity-only login when it has the service credential and is eligible.
	const auto client = approved.body.at("clientId").get<std::string>();
	const auto normal = as_service("login", Json{{"code", code_for("login", payload(host, client), {}, 900, other)}, {"codeVerifier", verifier}});
	LAPILLI_CHECK(normal.at("session").at("userId") == other && normal.at("session").at("scope") == "operator:identity");
}

LAPILLI_TEST("service connect owner pin: old numbers and existing mismatched registrations cannot change credentials") {
	auto& w = world();
	start_over();
	const auto late = code_for("link", payload());
	const auto redis_key = "service-connect:" + lapilli::crypto::sha256_hex(late);
	auto legacy = Json::parse(*w.redis.get(redis_key));
	legacy.erase("registrationOwner"); // Isolated fixture for an already-issued 486fe0f number.
	w.redis.set_ex(redis_key, legacy.dump(), 60);
	LAPILLI_CHECK(redeem(late).status == 401 && registrations() == "0");

	const auto service = connected();
	const auto expected = generation();
	const auto pending = code_for("relink", payload(), host);
	w.db.query("UPDATE managed_projects SET schema_definition=schema_definition-'operator_tenant' WHERE key=$1", {key});
	LAPILLI_CHECK(redeem(pending).status == 403 && generation() == expected && sign_in(service) == 200);
	LAPILLI_CHECK(refusal([&] { code_for("relink", payload(), host); }).starts_with("403"));
	const auto definition = Json{{"key", key}, {"connected_host", host}, {"operator_tenant", "personal"}};
	LAPILLI_CHECK(refusal([&] { w.command(admin, "managed_project", "update_schema", definition, key); }).starts_with("403"));
}

LAPILLI_TEST("service connect owner pin: an unread relink response cannot rotate a second time") {
	auto& w = world();
	const auto previous = connected();
	const auto code = code_for("relink", payload(), host);
	{
		asio::io_context io;
		tcp::socket socket(io);
		socket.connect({asio::ip::make_address("127.0.0.1"), w.port});
		http::request<http::string_body> request{http::verb::post, "/api/auth/service-connect/redeem", 11};
		request.set(http::field::host, "127.0.0.1");
		request.set(http::field::content_type, "application/json");
		request.body() = Json{{"code", code}, {"codeVerifier", verifier}, {"host", host}}.dump();
		request.prepare_payload();
		w.redis.command({"DEL", "ratelimit:service-connect:127.0.0.1"});
		http::write(socket, request);
		// Observe only the committed database generation. The client never reads the response.
		for (int attempt = 0; attempt < 300 && generation() == "0"; ++attempt)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	LAPILLI_CHECK(generation() == "1" && sign_in(previous) == 401);
	LAPILLI_CHECK(redeem(code).status == 401 && generation() == "1");
	const auto recovery = redeem(code_for("relink", payload(), host));
	LAPILLI_CHECK(recovery.status == 200 && generation() == "2" && sign_in(recovery.body) == 200);
}

LAPILLI_TEST("service connect owner pin: an organization tenant needs current membership and a matching issuer") {
	auto& w = world();
	start_over();
	const auto pin = *w.config.connect_owner;
	const auto org = w.command(admin, "organization", "create", Json{{"name", "Fixture"}, {"slug", app::random_uuid()}}).at("id").get<std::string>();
	w.config.connect_owner->tenant = app::random_uuid();
	LAPILLI_CHECK(refusal([&] { code_for("link", payload()); }).starts_with("401") && registrations() == "0");
	w.config.connect_owner->tenant = org;
	const auto stale = code_for("link", payload());
	w.config.oidc_issuer = "https://different.example.test";
	LAPILLI_CHECK(redeem(stale).status == 403 && registrations() == "0");
	w.config.oidc_issuer = pin.issuer;
	const auto service = redeem(code_for("link", payload()));
	w.config.connect_owner = pin;
	LAPILLI_CHECK(service.status == 200);
	OperatorSocket socket(service.body);
	const auto login = socket.ask("login", Json{{"code", service.body.at("loginCode")}, {"codeVerifier", verifier}});
	const auto facts = login.at("session");
	LAPILLI_CHECK(facts.at("tenantKind") == "organization" && facts.at("tenantId") == org && facts.at("membershipRole") == "owner");
	LAPILLI_CHECK(facts.at("issuer") == pin.issuer && facts.at("userId") == pin.user && facts.at("scope") == "operator:identity");
}

LAPILLI_TEST("service connect: without a domain it is off") {
	auto& config = world().config;
	config.connect_domain.clear();
	LAPILLI_CHECK_EQ(request(http::verb::get, "/api/auth/service-connect/about").status, 404);
	LAPILLI_CHECK(refusal([] { world().command(admin, "service_connect", "link", payload()); }).starts_with("400"));
	config.connect_domain = "example.test";
}

} // namespace cr::test

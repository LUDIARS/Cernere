// Domain: service-link
// 利用者の証明を端から端まで (実際の Postgres / Redis、Celeritas の接続): 発行、照会、失効の知らせ。

#include "app/auth_code.hpp"
#include "app/command_util.hpp"
#include "app/project_schema.hpp"
#include "app/service.hpp"
#include "core/paseto_keys.hpp"
#include "live_link_world.hpp"

using namespace cr;
using namespace cr::test;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

World& cr::test::world() {
	static World w(prepare_link);
	return w;
}

namespace {

constexpr auto issue_number = static_cast<Operation>(0x0505), check_number = static_cast<Operation>(0x0506), wait_number = static_cast<Operation>(0x0507),
               end_number = static_cast<Operation>(0x0508);
constexpr wire::LinkLimits quick{.look = 20ms, .hold = 300ms, .silence = 20000ms, .stale = 500ms};

Json operation(const std::string& action, const std::string& risk, const std::string& permission) {
	return Json{{"action", action}, {"risk", risk}, {"permissions", {permission}}};
}
const std::string edit = "service_operation.scene.edit";
void define(const std::string& project, const Json& definition) {
	world().db.query("UPDATE managed_projects SET schema_definition = $2::jsonb WHERE key = $1", {project, definition.dump()});
}
Json caller_definition(const std::string& name = "alpha") {
	return Json{{"hub_url", "https://" + name + ".example.test"},
	            {"service_operations", {operation("delegate.beta.scene.sync", "important", edit), operation("delegate.beta.scene.view", "read", "identity.basic"),
	                                    operation("delegate.beta.scene.erase", "important", edit), operation("delegate.beta.scene.odd", "important", edit)}}};
}
Json callee_definition() {
	return Json{{"service_operations", {operation("scene.sync", "important", edit), operation("scene.view", "read", "identity.basic"),
	                                    operation("scene.erase", "important", edit), operation("scene.odd", "sensitive_read", edit), operation("scene.alone", "read", "identity.basic")}},
	            {"session_operations", {"scene.sync", "scene.view", "scene.odd", "scene.alone"}}};
}
void agree(const std::string& project, const std::string& user = alice) {
	world().db.query("INSERT INTO user_service_consents (user_id, subject_kind, subject_key, declaration_version, granted, denied) VALUES ($1, 'project', $2, 1, $3, '[]') "
	                 "ON CONFLICT (user_id, subject_kind, subject_key) DO UPDATE SET revoked_at = NULL, granted = $3, decided_at = clock_timestamp()",
	                 {user, project, Json{"identity.basic", edit}.dump()});
}
/** alpha が beta の操作を、利用者の代わりに呼べる登録と同意から始める。 */
void prepare() {
	reset();
	define("alpha", caller_definition());
	define("beta", callee_definition());
	world().db.exec_script("UPDATE users SET auth_epoch = 0, role = 'general', access_status = 'active' WHERE login IN ('alice', 'bob'); DELETE FROM user_data_optouts;");
	for (const auto& project : {"alpha", "beta"}) {
		for (const auto& user : {alice, bob}) agree(project, user);
	}
}

/** セッションを開いたサービス。 */
struct Party {
	explicit Party(const std::string& name) : service(name, stage().keys.at(name)), name_(name) { open(); }
	void open() {
		LAPILLI_CHECK(wait_until([&] { return service.open_session() == "ok"; }));
		session = service.last.at("session").as_string();
		token = service.last.at("token").as_string();
	}
	std::string ask(Operation operation, Fields params) {
		if (params.find("session") == nullptr) params.set("session", session);
		return service.link(operation, token, params);
	}

	// ── 呼ぶ側 ──
	/** 利用者が、このサービスに今入ったときのセッションの証明。 */
	Fields log_in(const std::string& user = alice, bool bound = true) {
		const auto epoch = core::require_integer<std::int64_t>(world().column(user, "auth_epoch")), revision = core::require_integer<std::int64_t>(world().column(user, "mfa_revision"));
		const auto consent = world().db.query("SELECT " + app::cmd::iso("decided_at") + " FROM user_service_consents WHERE user_id = $1 AND subject_key = $2", {user, name_});
		const auto hub = "https://" + name_ + ".example.test";
		const auto grant = app::create_composite_grant(world().redis, Json{{"projectKey", name_}, {"audience", hub}, {"subjectId", user}, {"role", "general"},
		                                                                  {"source", {{"sub", user}, {"role", "general"}, {"mfaRevision", revision}, {"authEpoch", epoch}}},
		                                                                  {"consentRevision", *consent.rows.at(0)[0]}});
		const auto binding = lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32));
		const auto project_token = core::paseto::sign(*world().config.paseto, core::paseto::project_claims({grant, user, name_, "general", "name", hub}, core::now_ms(), app::random_uuid()));
		if (bound) authority("bind", Json{{"projectToken", project_token}, {"sessionBinding", binding}});
		return Fields::object({{"projectToken", project_token}, {"sessionBinding", binding}});
	}
	void log_out(const Fields& login) {
		authority("revoke", Json{{"projectToken", login.at("projectToken").as_string()}, {"sessionBinding", login.at("sessionBinding").as_string()}});
	}
	std::string prove(const Fields& login, const std::vector<std::string>& actions = {"scene.sync"}, const std::string& audience = "beta") {
		auto params = login;
		auto names = Fields::array();
		for (const auto& action : actions) names.push_back(action);
		params.set("audience", audience);
		params.set("actions", std::move(names));
		return ask(issue_number, params);
	}
	std::string proof(const Fields& login, const std::vector<std::string>& actions = {"scene.sync"}) {
		LAPILLI_CHECK_EQ(prove(login, actions), "ok");
		return service.last.at("token").as_string();
	}

	// ── 受ける側 ──
	/** "valid" か "invalid"。断られたら error の番号。 */
	std::string check(const std::string& proof) {
		const auto answer = ask(check_number, Fields::object({{"token", proof}}));
		if (answer != "ok") return answer;
		LAPILLI_CHECK_EQ(service.last.at("valid").as_bool(), service.last.find("watch") != nullptr);
		return service.last.at("valid").as_bool() ? "valid" : "invalid";
	}
	/** 失効を 1 回聞く。"<seq>: <数>"。 */
	std::string revoked(int after, const std::vector<int>& release = {}) {
		auto params = Fields::object({{"after", after}});
		if (!release.empty()) {
			auto numbers = Fields::array();
			for (const int number : release) numbers.push_back(number);
			params.set("release", std::move(numbers));
		}
		const auto answer = ask(wait_number, params);
		if (answer != "ok") return answer;
		return std::to_string(static_cast<int>(service.last.at("seq").as_number())) + ":" + std::to_string(service.last.at("revoked").items().size());
	}
	/** 失効が届くまで聞き続ける。 */
	bool hears(int after) {
		return wait_until([&] { return revoked(after) == std::to_string(after + 1) + ":1"; }, 3s);
	}

	Service service;
	std::string session, token;

private:
	void authority(const std::string& action, const Json& proof) {
		app::AuthDeps deps{world().db, *world().sessions, world().config};
		app::service::authority(deps, action, proof.dump(), "Bearer " + app::generate_project_token(world().config, "client-" + name_, name_, generation()));
	}
	[[nodiscard]] std::int64_t generation() const {
		return core::require_integer<std::int64_t>(*world().db.query("SELECT credential_generation FROM managed_projects WHERE key = $1", {name_}).rows.at(0)[0]);
	}
	std::string name_;
};

Json claims_of(const std::string& proof) { return core::paseto::verify(*world().config.paseto, proof, "beta", core::now_ms()); }

} // namespace

LAPILLI_TEST("委ねた操作の証明を受け取り、相手が確かめて見張り、ログアウトが届く") {
	prepare();
	const auto running = stage().open(quick);
	Party alpha("alpha"), beta("beta");
	const auto login = alpha.log_in();
	const auto proof = alpha.proof(login, {"scene.view", "scene.sync"});
	const auto lasts = alpha.service.last.at("expiresInMs").as_number();
	LAPILLI_CHECK(lasts > 290000 && lasts <= 300000);
	const auto claims = claims_of(proof);
	LAPILLI_CHECK_EQ(claims.at("kind").get<std::string>(), "user_for_service");
	LAPILLI_CHECK_EQ(claims.at("sub").get<std::string>(), alice);
	LAPILLI_CHECK_EQ(claims.at("act").get<std::string>(), "alpha");
	LAPILLI_CHECK(claims.at("actions") == (Json{"scene.sync", "scene.view"}));
	LAPILLI_CHECK_EQ(claims.at("cnf").at("spki").get<std::string>(), stage().keys.at("alpha").fingerprint);
	for (const auto* private_field : {"displayName", "role", "email", "compositeGrant"}) LAPILLI_CHECK(!claims.contains(private_field));

	LAPILLI_CHECK_EQ(beta.check(proof), "valid");
	const auto first = beta.service.last.at("watch").as_number();
	LAPILLI_CHECK_EQ(beta.check(alpha.proof(login)), "valid");
	LAPILLI_CHECK(beta.service.last.at("watch").as_number() > first);
	LAPILLI_CHECK_EQ(beta.revoked(0), "0:0"); // 変わらなければ、待ってから空
	const auto other = alpha.proof(alpha.log_in(bob));
	LAPILLI_CHECK_EQ(beta.check(other), "valid");

	alpha.log_out(login);
	LAPILLI_CHECK(beta.hears(0));
	LAPILLI_CHECK_EQ(beta.service.last.at("revoked").items().front().as_string(), claims.at("login").get<std::string>());
	LAPILLI_CHECK_EQ(beta.revoked(0), "1:1"); // 受け損ねても、もう一度届く
	LAPILLI_CHECK_EQ(beta.revoked(1), "1:0");
	LAPILLI_CHECK_EQ(beta.revoked(0), "3");
	LAPILLI_CHECK_EQ(beta.revoked(2), "3");
	LAPILLI_CHECK_EQ(beta.check(proof), "invalid");
	LAPILLI_CHECK_EQ(alpha.prove(login), "9");
	LAPILLI_CHECK_EQ(beta.check(other), "valid"); // ほかの人は、そのまま
}

LAPILLI_TEST("認めないログイン、登録と同意の足りない操作、呼べない相手には、証明を出さない") {
	prepare();
	const auto running = stage().open(quick);
	Party alpha("alpha"), beta("beta");
	const auto login = alpha.log_in();
	// 相手
	for (const std::string audience : {"gamma", "nobody", "cernere", "alpha"}) LAPILLI_CHECK_EQ(alpha.prove(login, {"scene.sync"}, audience), "4");
	LAPILLI_CHECK_EQ(beta.prove(login, {"scene.sync"}, "alpha"), "4");
	// 操作: 相手が受けると宣言していない、分類が違う、呼ぶ側に宣言が無い、どちらにも無い、認めるものとの混ざり
	for (const std::string action : {"scene.erase", "scene.odd", "scene.alone", "scene.nothing"}) {
		LAPILLI_CHECK_EQ(alpha.prove(login, {action}), "10");
		LAPILLI_CHECK_EQ(alpha.prove(login, {"scene.sync", action}), "10");
	}
	// ログイン
	LAPILLI_CHECK_EQ(alpha.prove(alpha.log_in(alice, false)), "9"); // 結び付けていない
	auto wrong = login;
	wrong.set("sessionBinding", std::string(43, 'b'));
	LAPILLI_CHECK_EQ(alpha.prove(wrong), "9");
	const auto proof = alpha.proof(login);
	auto passed_on = login;
	passed_on.set("projectToken", proof);
	LAPILLI_CHECK_EQ(alpha.prove(passed_on), "9");
	allow("beta", "alpha");
	LAPILLI_CHECK(wait_until([&] { return beta.prove(login, {"scene.sync"}, "alpha") == "9"; })); // ほかのサービスのログイン
	const auto ended = alpha.log_in();
	alpha.log_out(ended);
	LAPILLI_CHECK_EQ(alpha.prove(ended), "9");
	// 形
	LAPILLI_CHECK_EQ(alpha.prove(login, {}), "3");
	LAPILLI_CHECK_EQ(alpha.prove(login, {"scene.sync", "scene.sync"}), "3");
	LAPILLI_CHECK_EQ(alpha.prove(login, {""}), "3");
	auto extra = login;
	extra.set("more", 1);
	LAPILLI_CHECK_EQ(alpha.prove(extra), "3");
	auto malformed = login;
	malformed.set("sessionBinding", "short");
	LAPILLI_CHECK_EQ(alpha.prove(malformed), "3");
	auto closed = login;
	closed.set("session", "another");
	LAPILLI_CHECK_EQ(alpha.prove(closed), "5");
	// 今のセッションを開くより前のログイン
	alpha.open();
	LAPILLI_CHECK_EQ(alpha.prove(login), "9");
	LAPILLI_CHECK_EQ(alpha.prove(alpha.log_in()), "ok");
	// 同意が無い
	world().db.query("DELETE FROM user_service_consents WHERE user_id = $1 AND subject_key = 'beta'", {bob});
	const auto undecided = alpha.log_in(bob);
	LAPILLI_CHECK_EQ(alpha.prove(undecided), "10");
	agree("beta", bob);
	LAPILLI_CHECK_EQ(alpha.prove(undecided), "ok");
}

LAPILLI_TEST("照会は、自分に宛てた証明だけを有効と答える") {
	prepare();
	const auto running = stage().open(quick);
	Party alpha("alpha"), beta("beta"), gamma("gamma");
	const auto proof = alpha.proof(alpha.log_in());
	LAPILLI_CHECK_EQ(gamma.check(proof), "invalid");
	LAPILLI_CHECK_EQ(alpha.check(proof), "invalid");
	LAPILLI_CHECK_EQ(beta.check("not a proof"), "invalid");
	LAPILLI_CHECK_EQ(beta.check(proof.substr(0, proof.size() - 2) + "xx"), "invalid");
	LAPILLI_CHECK_EQ(beta.check(beta.token), "invalid"); // Cernere 宛ての資格
	auto forged = claims_of(proof);
	forged["kind"] = "service";
	LAPILLI_CHECK_EQ(beta.check(core::paseto::sign(*world().config.paseto, forged)), "invalid");
	forged = claims_of(proof);
	forged["exp"] = core::to_iso8601(core::now_ms() - 1000);
	LAPILLI_CHECK_EQ(beta.check(core::paseto::sign(*world().config.paseto, forged)), "invalid");
	LAPILLI_CHECK_EQ(beta.check(proof), "valid");
	LAPILLI_CHECK_EQ(beta.ask(check_number, Fields::object({{"token", proof}, {"more", 1}})), "3");
	LAPILLI_CHECK_EQ(beta.ask(check_number, Fields::object({{"token", proof}, {"session", "another"}})), "5");
}

LAPILLI_TEST("失効させるものは、どれも見張っている相手に届き、証明は通らなくなる") {
	const std::map<std::string, std::function<void(Party&, const Fields&)>> causes{
	    {"利用者の停止", [](Party&, const Fields&) { world().db.query("UPDATE users SET access_status = 'locked' WHERE id = $1", {alice}); }},
	    {"全部の端末のログアウト", [](Party&, const Fields&) { world().db.query("UPDATE users SET auth_epoch = auth_epoch + 1 WHERE id = $1", {alice}); }},
	    {"role の変更", [](Party&, const Fields&) { world().db.query("UPDATE users SET role = 'admin' WHERE id = $1", {alice}); }},
	    {"呼ぶ側への同意の取消", [](Party&, const Fields&) { world().db.query("UPDATE user_service_consents SET revoked_at = now() WHERE user_id = $1 AND subject_key = 'alpha'", {alice}); }},
	    {"相手への同意の取消", [](Party&, const Fields&) { world().db.query("UPDATE user_service_consents SET revoked_at = now() WHERE user_id = $1 AND subject_key = 'beta'", {alice}); }},
	    {"相手への同意のし直し", [](Party&, const Fields&) { agree("beta"); }},
	    {"権限の辞退", [](Party&, const Fields&) { world().db.query("INSERT INTO user_data_optouts (user_id, service_id, category_key) VALUES ($1, 'beta', $2)", {alice, "consent:" + edit}); }},
	    {"呼ぶ側の宣言の取り下げ", [](Party&, const Fields&) {
		     auto definition = caller_definition();
		     definition["service_operations"].erase(0);
		     define("alpha", definition);
	     }},
	    {"呼ぶ側の hub_url の取り下げ", [](Party&, const Fields&) {
		     auto definition = caller_definition();
		     definition.erase("hub_url");
		     define("alpha", definition);
	     }},
	    {"読めない同意の記録", [](Party&, const Fields&) { world().db.query("UPDATE user_service_consents SET granted = '5' WHERE user_id = $1 AND subject_key = 'beta'", {alice}); }},
	    {"相手の宣言の取り下げ", [](Party&, const Fields&) {
		     auto definition = callee_definition();
		     definition["session_operations"] = {"scene.view"};
		     define("beta", definition);
	     }},
	    {"組の取消", [](Party&, const Fields&) { allow("alpha", "beta", false); }},
	    {"呼ぶ側の登録の停止", [](Party&, const Fields&) { world().db.query("UPDATE managed_projects SET is_active = false WHERE key = 'alpha'", {}); }},
	    {"呼ぶ側の世代の変更", [](Party&, const Fields&) { world().db.query("UPDATE managed_projects SET credential_generation = credential_generation + 1 WHERE key = 'alpha'", {}); }},
	    {"呼ぶ側のセッションの開き直し", [](Party& alpha, const Fields&) { alpha.open(); }},
	    {"呼ぶ側が知らせたログアウト", [](Party& alpha, const Fields& login) {
		     LAPILLI_CHECK_EQ(alpha.ask(end_number, Fields::object({{"sessionBinding", login.at("sessionBinding")}})), "ok");
		     LAPILLI_CHECK(alpha.service.last.members().empty());
	     }},
	    {"ログインの記録の喪失", [](Party&, const Fields&) { world().redis.command({"FLUSHDB"}); }}};
	for (const auto& [name, cause] : causes) {
		prepare();
		const auto running = stage().open(quick);
		Party alpha("alpha"), beta("beta");
		const auto login = alpha.log_in();
		const auto proof = alpha.proof(login);
		LAPILLI_CHECK_EQ(beta.check(proof), "valid");
		LAPILLI_CHECK_EQ(beta.revoked(0), "0:0");
		cause(alpha, login);
		if (!beta.hears(0) || beta.check(proof) != "invalid") LAPILLI_CHECK_EQ(name, "届かない");
	}
}

LAPILLI_TEST("関係の無い変化では失効しない") {
	prepare();
	const auto running = stage().open(quick);
	Party alpha("alpha"), beta("beta");
	const auto login = alpha.log_in(), other = alpha.log_in(bob);
	LAPILLI_CHECK_EQ(beta.check(alpha.proof(login)), "valid");
	world().db.query("UPDATE users SET display_name = 'Alice', updated_at = now() WHERE id = $1", {alice});
	world().db.query("UPDATE users SET access_status = 'locked' WHERE id = $1", {bob});
	auto definition = callee_definition();
	definition["session_operations"].push_back("scene.erase"); // 増えた
	define("beta", definition);
	LAPILLI_CHECK_EQ(alpha.ask(end_number, Fields::object({{"sessionBinding", other.at("sessionBinding")}})), "ok");
	LAPILLI_CHECK_EQ(beta.ask(end_number, Fields::object({{"sessionBinding", login.at("sessionBinding")}})), "ok"); // ほかのサービスのログイン
	LAPILLI_CHECK_EQ(beta.revoked(0), "0:0");
	LAPILLI_CHECK_EQ(beta.revoked(0), "0:0");
	LAPILLI_CHECK_EQ(alpha.prove(login, {"scene.erase"}), "ok"); // 登録が増えれば、すぐ使える
	// 後から委ねた操作の取り下げも、同じログインの失効になる。
	define("beta", callee_definition());
	LAPILLI_CHECK(beta.hears(0));
}

LAPILLI_TEST("見張りは番号でやめ、上限を超えたら断り、失効を聞きに来ないサービスのセッションは終わる") {
	prepare();
	auto limits = quick;
	limits.watches = 1;
	{
		const auto running = stage().open(limits);
		Party alpha("alpha"), beta("beta");
		const auto login = alpha.log_in(), other = alpha.log_in(bob);
		LAPILLI_CHECK_EQ(beta.check(alpha.proof(login)), "valid");
		const auto old = static_cast<int>(beta.service.last.at("watch").as_number());
		const auto waiting = alpha.proof(other);
		LAPILLI_CHECK_EQ(beta.check(waiting), "6 retryable");
		LAPILLI_CHECK_EQ(beta.check(alpha.proof(login)), "valid");
		const auto now = static_cast<int>(beta.service.last.at("watch").as_number());
		LAPILLI_CHECK_EQ(beta.revoked(0, {old}), "0:0");
		LAPILLI_CHECK_EQ(beta.check(waiting), "6 retryable"); // 行き違った番号では、消えていない
		LAPILLI_CHECK_EQ(beta.revoked(0, {now}), "0:0");
		LAPILLI_CHECK_EQ(beta.check(waiting), "valid");
		alpha.log_out(login);
		LAPILLI_CHECK_EQ(beta.revoked(0), "0:0"); // やめた見張りには届かない
		for (const auto& bad : {Fields(-1), Fields("0")}) LAPILLI_CHECK_EQ(beta.ask(wait_number, Fields::object({{"after", bad}})), "3");
		LAPILLI_CHECK_EQ(beta.ask(wait_number, Fields::object({{"after", 0}, {"release", 1}})), "3");
	}
	limits = quick;
	limits.silence = 600ms;
	const auto running = stage().open(limits);
	Party alpha("alpha"), beta("beta");
	const auto proof = alpha.proof(alpha.log_in());
	std::atomic<bool> done{false};
	// 一覧は待ち続ける。失効は聞きに来ない。
	std::jthread register_loop([&] {
		while (!done) {
			for (auto* party : {&alpha.service, &beta.service}) {
				static_cast<void>(party->ask("cernere", 0x0503, party == &alpha.service ? alpha.token : beta.token,
				                             Fields::object({{"session", party == &alpha.service ? alpha.session : beta.session}, {"revision", ""}})));
			}
			std::this_thread::sleep_for(50ms);
		}
	});
	std::this_thread::sleep_for(900ms);
	LAPILLI_CHECK_EQ(beta.check(proof), "valid"); // 見張りが無い間は、聞きに来なくてよい
	LAPILLI_CHECK(wait_until([&] { return beta.check(proof) == "5"; }, 3s));
	done = true;
}

LAPILLI_TEST("ログインの状態を読めない間は、失効が無いとは答えない") {
	prepare();
	const auto running = stage().open(quick);
	Party alpha("alpha"), beta("beta");
	const auto proof = alpha.proof(alpha.log_in());
	LAPILLI_CHECK_EQ(beta.check(proof), "valid");
	stage().db->broken = true;
	LAPILLI_CHECK(wait_until([&] { return beta.revoked(0) == "7 retryable"; }));
	LAPILLI_CHECK_EQ(beta.check(proof), "7 retryable");
	stage().db->broken = false;
	LAPILLI_CHECK(wait_until([&] { return beta.revoked(0) == "0:0"; }));
	LAPILLI_CHECK_EQ(beta.check(proof), "valid");
}

LAPILLI_TEST("ログインの期限が過ぎて記録が消えるのは、ログアウトではない") {
	prepare();
	app::service::SessionLogin login;
	login.grant = app::random_uuid();
	login.binding = std::string(43, 'c');
	const auto out = [&](std::int64_t expires) {
		login.expires = core::now_ms() + expires;
		return static_cast<bool>(app::service::signed_out(world().redis, {&login}).front());
	};
	LAPILLI_CHECK(out(60000));
	LAPILLI_CHECK(!out(-1000));
	world().redis.set_ex("composite-session:" + login.grant, "active:" + login.binding, 60);
	LAPILLI_CHECK(!out(60000));
	world().redis.set_ex("composite-session:" + login.grant, "revoked:" + login.binding, 60);
	LAPILLI_CHECK(out(60000));
	LAPILLI_CHECK(out(-1000));
	LAPILLI_CHECK(app::service::signed_out(world().redis, {}).empty());
}

LAPILLI_TEST("session_operations には、宣言した操作の名前だけを、管理者だけが書ける") {
	prepare();
	const auto update = [](Json definition, const std::string& by = admin) {
		definition["project"] = Json{{"name", "Beta"}, {"description", ""}};
		return refusal([&] { app::update_schema(world().db, world().redis, world().config, "beta", definition, {.admin = by}); });
	};
	const auto stored = [] {
		return lapilli::json::parse(*world().db.query("SELECT schema_definition::text FROM managed_projects WHERE key = 'beta'", {}).rows.at(0)[0]).value("session_operations", Json());
	};
	const auto good = callee_definition();
	LAPILLI_CHECK_EQ(update(good), "ok");
	LAPILLI_CHECK(stored() == good.at("session_operations"));
	for (const Json& bad : {Json{"scene.nothing"}, Json{"scene.sync", "scene.sync"}, Json("scene.sync"), Json{1}}) {
		auto definition = good;
		definition["session_operations"] = bad;
		LAPILLI_CHECK(update(definition).starts_with("400 Invalid definition: session_operations"));
	}
	auto upload = good;
	upload["service_operations"][0]["upload"] = Json{{"maximumBytes", 10}, {"timeoutSeconds", 10}};
	LAPILLI_CHECK(update(upload).starts_with("400 Invalid definition: session_operations"));
	// 送らなければ、前のものが残る。サービス自身は変えられない。
	LAPILLI_CHECK_EQ(update(Json::object()), "ok");
	LAPILLI_CHECK(stored() == good.at("session_operations"));
	LAPILLI_CHECK_EQ(update(Json{{"session_operations", Json::array()}}, ""), "ok");
	LAPILLI_CHECK(stored() == good.at("session_operations"));
}

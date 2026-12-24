// Domain: native-live-verification
// Node 版の vitest のうち、ほかのテストに対応の無かった振る舞い。判定は parity_samples (Node の答え) と照合し、
// 委任・upload・顔の同意・連携の権限は実際の Postgres / Redis とソケット越しに確かめる。

#include <future>

#include "app/consent.hpp"
#include "app/dispatch.hpp"
#include "app/identity.hpp"
#include "app/pairing.hpp"
#include "app/project_dispatch.hpp"
#include "app/project_schema.hpp"
#include "app/user_session.hpp"
#include "core/bcrypt.hpp"
#include "core/paseto_keys.hpp"
#include "live_world.hpp"
#include "sample_data.hpp"

using namespace cr;
using namespace cr::test;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

World& cr::test::world() {
	static World w([](World& s) {
		const std::string seed(32, 'k');
		s.config.paseto = core::paseto::Keyset{"v1", seed, core::paseto::ed25519_public_from_seed(seed), {}};
		s.config.paseto->verify_keys.push_back({"v1", s.config.paseto->public_key, true});
	});
	return w;
}

namespace {

const Json& samples() {
	static const Json parsed = cr::test::sample_data("parity_samples.json");
	return parsed;
}
/** キーの順を問わない比較 (JSONB は順を保たない)。 */
nlohmann::json plain(const Json& value) { return nlohmann::json::parse(lapilli::json::stringify(value)); }

void add_project(const std::string& key, const Json& definition) {
	world().db.query("INSERT INTO managed_projects (key, storage_slug, name, client_id, client_secret_hash, schema_definition) VALUES ($1, lower($1), $1, $1 || '-client', 'unused', $2::jsonb) "
	                 "ON CONFLICT (key) DO UPDATE SET schema_definition = $2::jsonb",
	                 {key, lapilli::json::stringify(definition)});
}
std::string project_token(const std::string& key, std::int64_t generation = 0) {
	const Json claims{{"sub", key + "-client"}, {"projectKey", key}, {"credentialGeneration", generation}, {"tokenType", "project"}};
	return "Bearer " + core::jwt::sign_hs256(claims, world().config.jwt_secret, core::now_ms() / 1000, 900);
}
Reply post(const std::string& path, const Json& body, const std::string& authorization, const std::string& ip = "198.51.100.7") {
	return request(http::verb::post, path, {{"Authorization", authorization}, {"Content-Type", "application/json"}, {"CF-Connecting-IP", ip}}, lapilli::json::stringify(body));
}

// ── 委任と upload ──

const std::string digest_d(43, 'd'), digest_h(43, 'h'), digest_x(43, 'x'), binding(43, 's'), upload_binding(43, 'r');
const std::string source_audience = "https://source.example.test", target_audience = "https://target.example.test";

/** 呼び出し元 (source) と呼び出し先 (target)、両方に同意した利用者、結び付け済みのセッション。 */
struct Delegation {
	Json session;
	Delegation() {
		auto& w = world();
		reset();
		for (const std::string key : {"source", "target"}) consent(key);
		const std::string verifier = "verifier-0123456789-0123456789-0123456789-abc";
		const auto challenge = lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(verifier));
		const auto code = post("/api/auth/composite-session-code", Json{{"target", source_audience}, {"client_id", "source-client"}, {"code_challenge", challenge}}, "Bearer " + w.token_for(alice));
		const auto exchanged = post("/api/auth/exchange", Json{{"code", code.body.at("authCode")}, {"code_verifier", verifier}}, project_token("source"));
		LAPILLI_CHECK_EQ(exchanged.error(), std::string());
		LAPILLI_CHECK_EQ(code.error(), std::string());
		session = Json{{"projectToken", exchanged.body.at("projectToken")}, {"sessionBinding", binding}};
		LAPILLI_CHECK_EQ(call("bind", session).status, 200);
	}
	static void consent(const std::string& key) {
		world().db.query("INSERT INTO user_service_consents (user_id, subject_kind, subject_key, declaration_version, granted, denied) "
		                 "VALUES ($1, 'project', $2, 1, '[\"identity.basic\",\"service_operation.go\"]', '[]') "
		                 "ON CONFLICT (user_id, subject_kind, subject_key) DO UPDATE SET granted = excluded.granted, denied = '[]', revoked_at = NULL",
		                 {alice, key});
	}
	/** 両方の宣言を元に戻す。 */
	static void reset(const Json& limits = Json{{"maximumBytes", 1024}, {"timeoutSeconds", 60}}) {
		const Json permissions = Json::array({"service_operation.go"});
		add_project("source", Json{{"hub_url", source_audience}, {"composite_origins", Json::array({source_audience})},
		                           {"service_operations", Json::array({Json{{"action", "delegate.target.records.read"}, {"risk", "sensitive_read"}, {"permissions", permissions}},
		                                                               Json{{"action", "delegate.target.media.write"}, {"risk", "important"}, {"permissions", permissions}}})}});
		add_project("target", Json{{"hub_url", target_audience},
		                           {"service_operations", Json::array({Json{{"action", "records.read"}, {"risk", "sensitive_read"}, {"permissions", permissions}},
		                                                               Json{{"action", "media.write"}, {"risk", "important"}, {"permissions", permissions}, {"upload", limits}}})}});
	}
	static Reply call(const std::string& route, const Json& body, const std::string& as = "source", std::int64_t generation = 0) {
		return post("/api/auth/service/" + route, body, project_token(as, generation));
	}
	Json operation(const std::string& action = "records.read") const {
		return Json{{"action", action}, {"method", action == "records.read" ? "GET" : "PUT"}, {"path", "/api/records/1"}, {"resource", "/api/records/1"}, {"contentDigest", digest_d}, {"headersDigest", digest_h}, {"requestId", app::random_uuid()}};
	}
	Reply delegate(Json operation, const std::string& audience = target_audience) const {
		operation.update(session);
		operation["targetProject"] = "target";
		operation["targetAudience"] = audience;
		return call(operation.contains("byteLength") ? "delegate-upload" : "delegate", operation);
	}
	/** 発行して、呼び出し先が送る中身を返す。 */
	Json issue() const {
		auto op = operation();
		op["delegationToken"] = delegate(op).body.at("delegationToken");
		return op;
	}
	static int consume(const Json& body, std::int64_t generation = 0, const std::string& as = "target") { return call("consume-delegation", body, as, generation).status; }
	Json arrive() const {
		auto op = operation("media.write");
		op["byteLength"] = 16;
		const auto token = delegate(op).body.at("arrivalToken");
		op.erase("byteLength");
		op.erase("contentDigest");
		op.update(Json{{"arrivalToken", token}, {"requestBinding", upload_binding}, {"risk", "important"}, {"limits", Json{{"maximumBytes", 1024}, {"timeoutSeconds", 60}}}});
		return op;
	}
	/** 受け付け済みの upload を、終わりの要求の形で返す。 */
	Json reserve() const {
		auto body = arrive();
		const auto begun = call("begin-upload", body, "target");
		LAPILLI_CHECK_EQ(begun.status, 200);
		body.erase("arrivalToken");
		body.erase("limits");
		body.update(Json{{"receipt", begun.body.at("receipt")}, {"byteLength", 16}, {"contentDigest", digest_d}});
		return body;
	}
	static int finish(const Json& body) { return call("finalize-upload", body, "target").status; }
};

void sql(const std::string& statement) { world().db.exec_script(statement); }

} // namespace

LAPILLI_TEST("プロジェクトの定義の検査と、保存する形が Node 版と同じ") {
	auto& w = world();
	w.db.query("INSERT INTO managed_projects (key, storage_slug, name, client_id, client_secret_hash) VALUES ('parity', 'parity', 'Parity', 'parity-client', 'unused')");
	for (const auto& sample : samples().at("definitions")) {
		w.db.query("UPDATE managed_projects SET name = 'Parity', description = '', schema_definition = '{}' WHERE key = 'parity'");
		auto payload = sample.at("input");
		if (!payload.contains("project")) payload["project"] = Json::object();
		for (const auto& [name, value] : {std::pair{"key", "parity"}, {"name", "Parity"}}) {
			if (!payload["project"].contains(name)) payload["project"][name] = value;
		}
		const auto result = refusal([&] { app::update_schema(w.db, w.redis, w.config, "parity", payload, {.admin = admin}); });
		if ((result == "ok") != sample.at("ok").get<bool>()) LAPILLI_CHECK_EQ(lapilli::json::stringify(sample.at("input")) + " -> " + result, std::string("Node: ") + (sample.at("ok") == true ? "ok" : "refused"));
		if (sample.at("ok") != true || result != "ok") {
			LAPILLI_CHECK(result.starts_with("400 ") || result == "ok");
			continue;
		}
		const auto stored = plain(lapilli::json::parse(*w.db.query("SELECT schema_definition FROM managed_projects WHERE key = 'parity'").rows[0][0]));
		const auto expected = plain(sample.at("stored"));
		if (stored != expected) LAPILLI_CHECK_EQ(stored.dump(), expected.dump());
	}
}

LAPILLI_TEST("操作の分類・送り先・Composite の origin・端末の表示名が Node 版と同じ") {
	for (const auto& sample : samples().at("policies")) {
		const auto& definition = sample.at("definition");
		if (sample.contains("error")) {
			LAPILLI_CHECK_EQ(refusal([&] { app::require_service_operation_policy(definition, "media.write"); }), "403 " + sample.at("error").get<std::string>());
		} else {
			LAPILLI_CHECK_EQ(lapilli::json::stringify(app::require_service_operation_policy(definition, "media.write")), lapilli::json::stringify(sample.at("policy")));
		}
	}
	const auto allowed = samples().at("allowed").get<std::vector<std::string>>();
	for (const auto& s : samples().at("targets")) {
		const auto target = s.at("target").get<std::string>();
		if (app::is_origin_allowed(target, allowed) != s.at("ok").get<bool>()) LAPILLI_CHECK_EQ(target, std::string("differs"));
		LAPILLI_CHECK(!app::is_origin_allowed(target, {}));
	}
	for (const auto& s : samples().at("origins")) {
		const auto& value = s.at("value");
		const bool same = app::is_composite_origin(value, "svc", false) == s.at("ok").get<bool>() && app::is_composite_origin(value, "cernere-test", true) == s.at("test").get<bool>() && app::is_composite_origin(value, "svc", true) == s.at("other").get<bool>();
		if (!same) LAPILLI_CHECK_EQ(lapilli::json::stringify(value), std::string("differs"));
	}
	for (const auto& s : samples().at("agents")) LAPILLI_CHECK_EQ(app::pairing::device_label(s.at("agent").get<std::string>()), s.at("label").get<std::string>());
}

LAPILLI_TEST("共有を受けている列の宣言は、共有元の今の許可の範囲だけ") {
	auto& w = world();
	for (const auto& s : samples().at("sharing")) {
		if (s.at("source").is_null()) {
			w.db.query("DELETE FROM managed_projects WHERE key = 'vantan_user'");
		} else {
			add_project("vantan_user", s.at("source"));
		}
		const auto key = s.at("key").get<std::string>();
		add_project(key, Json::object());
		w.db.query("UPDATE managed_projects SET storage_slug = 'own_' || lower(key) WHERE key = $1", {key});
		auto payload = samples().at("own");
		payload["signup_fields"] = s.at("declaration");
		payload["profile_access"] = Json{{"users", "all"}, {"read", Json::array()}, {"write", Json::array()}};
		payload["project"] = Json{{"key", key}, {"name", key}};
		const auto result = refusal([&] { app::update_schema(w.db, w.redis, w.config, key, payload, {.admin = admin}); });
		std::string expected;
		for (const auto& e : s.at("errors")) expected += (expected.empty() ? "" : "; ") + e.get<std::string>();
		// 形だけの誤り (列名の重複) は、C++ 版では項目を挙げずに断る。
		if (expected.find("duplicate column name") != std::string::npos) expected = "signup_fields.(root): invalid declaration";
		LAPILLI_CHECK_EQ(result, expected.empty() ? "ok" : "400 Invalid signup_fields declaration: " + expected);
	}
}

LAPILLI_TEST("委任: 中身が 1 つでも違えば通らず、試した券は使い切る") {
	const Delegation d;
	auto body = d.issue();
	LAPILLI_CHECK(Delegation::consume(body) == 200 && Delegation::consume(body) == 403);
	for (const auto& [name, value] : std::map<std::string, std::string>{{"method", "DELETE"}, {"path", "/api/records/2"}, {"contentDigest", digest_x}, {"headersDigest", digest_x}, {"requestId", app::random_uuid()}, {"action", "media.write"}}) {
		body = d.issue();
		auto changed = body;
		changed[name] = value;
		if (name == "path") changed["resource"] = value;
		if (Delegation::consume(changed) != 403) LAPILLI_CHECK_EQ(name, std::string("accepted"));
	}
	body = d.issue();
	auto changed = body;
	changed["resource"] = "/api/records/2"; // path と resource は同じでなければ形の誤り
	LAPILLI_CHECK_EQ(Delegation::consume(changed), 400);
	LAPILLI_CHECK_EQ(d.delegate(d.operation(), "https://other.example.test").status, 403);
	LAPILLI_CHECK_EQ(Delegation::consume(d.issue(), 0, "source"), 403);

	// 同時に使っても通るのは 1 つ。
	body = d.issue();
	std::vector<std::future<int>> attempts;
	for (int i = 0; i < 6; ++i) attempts.push_back(std::async(std::launch::async, [&body] { return Delegation::consume(body); }));
	int passed = 0;
	for (auto& attempt : attempts) passed += attempt.get() == 200 ? 1 : 0;
	LAPILLI_CHECK_EQ(passed, 1);
}

LAPILLI_TEST("委任: 発行した後に、呼び出し先の鍵・双方の同意・分類・元のセッションが変われば通らない") {
	const Delegation d;
	auto body = d.issue();
	sql("UPDATE managed_projects SET credential_generation = 4 WHERE key = 'target'");
	LAPILLI_CHECK(Delegation::consume(body) == 401 && Delegation::consume(body, 4) == 403);
	sql("UPDATE managed_projects SET credential_generation = 0 WHERE key = 'target'");
	body = d.issue();
	sql("UPDATE managed_projects SET credential_generation = 5 WHERE key = 'source'");
	LAPILLI_CHECK_EQ(Delegation::consume(body), 403);
	sql("UPDATE managed_projects SET credential_generation = 0 WHERE key = 'source'");
	body = d.issue();
	sql("UPDATE user_service_consents SET revoked_at = now() WHERE subject_key = 'target'");
	LAPILLI_CHECK(Delegation::consume(body) == 403 && d.delegate(d.operation()).status == 403);
	sql("UPDATE user_service_consents SET revoked_at = NULL, decided_at = decided_at + interval '1 second' WHERE subject_key = 'target'");
	LAPILLI_CHECK(Delegation::consume(d.issue()) == 200);
	body = d.issue();
	sql("UPDATE managed_projects SET schema_definition = jsonb_set(schema_definition, '{service_operations}', '[]') WHERE key = 'source'");
	LAPILLI_CHECK(Delegation::consume(body) == 403 && d.delegate(d.operation()).status == 403);
	Delegation::reset();
	body = d.issue();
	sql("UPDATE user_service_consents SET granted = '[\"identity.basic\"]' WHERE subject_key = 'source'");
	LAPILLI_CHECK(Delegation::consume(body) >= 401 && d.delegate(d.operation()).status >= 401);
}

LAPILLI_TEST("upload: 届いたときの中身・途中の変更・同時の完了") {
	const Delegation d;
	for (const Json& change : {Json{{"action", "media.other"}}, Json{{"method", "POST"}}, Json{{"path", "/api/media/2"}, {"resource", "/api/media/2"}}, Json{{"headersDigest", digest_x}}, Json{{"requestId", app::random_uuid()}}, Json{{"risk", "read"}}}) {
		auto body = d.arrive();
		body.update(change);
		if (Delegation::call("begin-upload", body, "target").status < 400) LAPILLI_CHECK_EQ(lapilli::json::stringify(change), std::string("accepted"));
	}
	// upload の券は、ふつうの委任の口では使えない。
	auto arrival = d.arrive();
	auto ordinary = d.operation("media.write");
	ordinary["requestId"] = arrival.at("requestId");
	ordinary["delegationToken"] = arrival.at("arrivalToken");
	LAPILLI_CHECK_EQ(Delegation::consume(ordinary), 403);

	for (const auto& [change, restore] : std::vector<std::pair<std::string, std::string>>{
	         {"UPDATE user_service_consents SET revoked_at = now() WHERE subject_key = 'target'", "UPDATE user_service_consents SET revoked_at = NULL WHERE subject_key = 'target'"},
	         {"UPDATE user_service_consents SET granted = '[\"identity.basic\"]' WHERE subject_key = 'target'", "UPDATE user_service_consents SET granted = '[\"identity.basic\",\"service_operation.go\"]' WHERE subject_key = 'target'"},
	         {"UPDATE managed_projects SET schema_definition = jsonb_set(schema_definition, '{service_operations,1,upload,maximumBytes}', '8') WHERE key = 'target'",
	          "UPDATE managed_projects SET schema_definition = jsonb_set(schema_definition, '{service_operations,1,upload,maximumBytes}', '1024') WHERE key = 'target'"},
	         {"UPDATE users SET auth_epoch = auth_epoch + 1 WHERE login = 'alice'", "UPDATE users SET auth_epoch = auth_epoch - 1 WHERE login = 'alice'"}}) {
		const auto body = d.reserve();
		sql(change);
		if (Delegation::finish(body) < 400) LAPILLI_CHECK_EQ(change, std::string("accepted"));
		sql(restore);
		LAPILLI_CHECK_EQ(Delegation::finish(body), 403); // 元に戻しても、使い切った receipt は使えない
	}
	const auto body = d.reserve();
	std::vector<std::future<int>> attempts;
	for (int i = 0; i < 6; ++i) attempts.push_back(std::async(std::launch::async, [&body] { return Delegation::finish(body); }));
	int passed = 0;
	for (auto& attempt : attempts) passed += attempt.get() == 200 ? 1 : 0;
	LAPILLI_CHECK_EQ(passed, 1);
}

LAPILLI_TEST("顔の同意は 365 日、失効の指示は 30 日で回収する") {
	auto& w = world();
	const std::string facility = app::random_uuid(), other = app::random_uuid();
	for (const auto& id : {facility, other}) w.db.query("INSERT INTO organizations (id, name, slug, created_by) VALUES ($1::uuid, 'F', $1::uuid::text, $2)", {id, admin});
	const auto consent = [&](const std::string& user, const std::string& where, const std::string& age) {
		w.db.query("INSERT INTO face_consents (id, user_id, facility_id, policy_version, at) VALUES ($1, $2, $3, 'face-local-v1', now() - $4::interval)", {app::random_uuid(), user, where, age});
	};
	consent(alice, facility, "366 days");
	consent(alice, other, "364 days");
	consent(bob, facility, "366 days");
	const auto active = [&] { return w.db.query("SELECT 1 FROM face_consents WHERE revoked_at IS NULL").size(); };
	const auto orders = [&] { return *w.db.query("SELECT coalesce(string_agg(DISTINCT reason, ','), '') || count(*) FROM face_revocations").rows[0][0]; };
	// 本人が見たときは、本人の分だけ。
	const auto own = app::identity::scoped(w.db, "identity-face-consent-status", alice, Json::object());
	LAPILLI_CHECK(own.at("items").size() == 1 && own.at("items").at(0).at("facilityId") == other && own.at("items").at(0).at("reconsentRequired") == false);
	LAPILLI_CHECK(active() == 2 && orders() == "consent_expired1");
	app::identity::purge(w.db);
	LAPILLI_CHECK(active() == 1 && orders() == "consent_expired2");
	app::identity::purge(w.db);
	LAPILLI_CHECK_EQ(orders(), std::string("consent_expired2"));
	w.db.query("UPDATE face_revocations SET at = now() - interval '31 days' WHERE user_id = $1", {bob});
	app::identity::purge(w.db);
	LAPILLI_CHECK_EQ(orders(), std::string("consent_expired1"));
	// 同意の行が無くても、施設が分かっていれば指示は積む。施設の指定が無ければ、在籍した施設ごとに 1 件。
	auto done = app::identity::scoped(w.db, "identity-face-consent-revoke", bob, Json{{"facilityId", other}});
	LAPILLI_CHECK(done.at("revoked") == 0 && orders() == "consent_expired,withdrawn2");
	done = app::identity::scoped(w.db, "identity-face-consent-revoke", alice, Json::object());
	LAPILLI_CHECK(done.at("revoked") == 1 && done.at("facilities").size() == 2 && orders() == "consent_expired,withdrawn4");
}

LAPILLI_TEST("有効な role は連携の主に従い、食い違うトークンは失効する") {
	auto& w = world();
	const auto old_token = "Bearer " + w.token_for(bob);
	const auto status = [](const std::string& token) { return request(http::verb::get, "/api/auth/me", {{"Authorization", token}}).status; };
	const auto role = [&](const std::string& user) {
		const auto r = app::load_effective_role(w.db, user);
		return r ? r->role : "(none)";
	};
	LAPILLI_CHECK(role(bob) == "general" && !app::is_effective_admin(w.db, bob) && role(app::random_uuid()) == "(none)" && status(old_token) == 200);
	const auto federation = app::random_uuid();
	w.db.query("INSERT INTO account_federations (id, subject_id, primary_user_id) VALUES ($1, $1, $2)", {federation, admin});
	for (const auto& user : {admin, bob}) w.db.query("INSERT INTO account_federation_members (federation_id, user_id, joined_via) VALUES ($1, $2, 'founder')", {federation, user});
	LAPILLI_CHECK(role(bob) == "admin" && app::is_effective_admin(w.db, bob));
	LAPILLI_CHECK_EQ(status(old_token), 401);
	auto claims = core::jwt::verify_hs256(old_token.substr(7), w.config.jwt_secret, core::now_ms() / 1000);
	claims["role"] = "admin";
	const auto as_admin = "Bearer " + core::jwt::sign_hs256(claims, w.config.jwt_secret, core::now_ms() / 1000, 900);
	LAPILLI_CHECK_EQ(status(as_admin), 200);
	w.db.query("UPDATE users SET access_status = 'locked' WHERE id = $1", {admin});
	LAPILLI_CHECK(role(bob) == "general" && !app::is_effective_admin(w.db, bob));
	w.db.query("UPDATE users SET access_status = 'active' WHERE id = $1", {admin});
	w.db.query("UPDATE account_federations SET primary_user_id = $2 WHERE id = $1", {federation, bob});
	LAPILLI_CHECK(role(bob) == "general" && role(admin) == "general");
	w.db.query("DELETE FROM account_federations WHERE id = $1", {federation});
	LAPILLI_CHECK(role(bob) == "general" && role(admin) == "admin" && status(as_admin) == 401 && status(old_token) == 200);
}

LAPILLI_TEST("承認待ちの利用者に許すのは自分の分だけ") {
	const auto allowed = [](const std::string& module, const std::string& action, const Json& payload = Json::object()) { return app::is_allowed_while_pending(alice, module, action, payload); };
	for (const auto& [module, action] : std::vector<std::pair<std::string, std::string>>{{"profile", "set_display_name"}, {"device_session", "list"}, {"login_alert", "start"}, {"security_event", "list"}, {"user_access", "apply"}, {"user_access", "status"}, {"signup_fields", "for_return"}, {"signup_fields", "save"}}) {
		LAPILLI_CHECK(allowed(module, action));
	}
	for (const auto& [module, action] : std::vector<std::pair<std::string, std::string>>{{"user", "search"}, {"organization", "list"}, {"member", "list"}, {"managed_project", "my_data"}, {"user_access", "decide"}, {"unknown_module", "anything"}, {"user", "get"}}) {
		LAPILLI_CHECK(!allowed(module, action));
	}
	LAPILLI_CHECK(allowed("user", "get", Json{{"userId", alice}}) && !allowed("user", "get", Json{{"userId", bob}}));
	LAPILLI_CHECK(allowed("user", "delete_account") && allowed("user", "delete_account", Json{{"userId", alice}}) && !allowed("user", "delete_account", Json{{"userId", bob}}));
}

LAPILLI_TEST("ブラウザの事前確認の応答は、画面の origin だけを許す") {
	asio::io_context io;
	tcp::socket socket(io);
	socket.connect({asio::ip::make_address("127.0.0.1"), world().port});
	http::request<http::string_body> req{http::verb::options, "/api/auth/login", 11};
	req.set(http::field::host, "127.0.0.1");
	req.set(http::field::origin, "https://evil.example.test");
	http::write(socket, req);
	beast::flat_buffer buffer;
	http::response_parser<http::string_body> parser;
	parser.skip(true);
	http::read(socket, buffer, parser);
	const auto& raw = parser.get();
	LAPILLI_CHECK_EQ(raw.result_int(), 204U);
	LAPILLI_CHECK_EQ(std::string(raw["Access-Control-Allow-Origin"]), frontend);
	LAPILLI_CHECK_EQ(std::string(raw["Access-Control-Allow-Credentials"]), std::string("true"));
	LAPILLI_CHECK_EQ(std::string(raw["Access-Control-Allow-Methods"]), std::string("GET, POST, PUT, DELETE, OPTIONS"));
}

LAPILLI_TEST("Voluptas のアンケートは、その project だけが扱える") {
	const Json payload{{"userId", alice}, {"surveyId", app::random_uuid()}, {"surveyIds", Json::array()}, {"answers", Json::array()}};
	for (const std::string key : {"volputas", "EducationLab"}) {
		app::ProjectCommandContext ctx{.project_key = key, .db = world().db, .config = world().config, .projects = world().projects, .redis = world().redis};
		for (const std::string action : {"list_response_statuses", "get_response", "save_response"}) {
			LAPILLI_CHECK_EQ(refusal([&] { world().project_dispatcher.dispatch(ctx, "voluptas_survey", action, payload); }), std::string("403 Voluptas survey commands require the Voluptas project"));
		}
	}
}

LAPILLI_TEST("project の資格情報は、有効・key・client・世代のすべてが今と合うときだけ") {
	auto& w = world();
	add_project("ready", Json::object());
	sql("UPDATE managed_projects SET credential_generation = 2 WHERE key = 'ready'");
	const auto current = [&](const std::string& client, const std::string& key, std::int64_t generation) { return app::is_current_project_credential(w.db, client, key, generation); };
	LAPILLI_CHECK(current("ready-client", "ready", 2));
	LAPILLI_CHECK(!current("ready-client", "missing", 2) && !current("ready-client", "source", 2) && !current("other-client", "ready", 2) && !current("ready-client", "ready", 1) && !current("ready-client", "ready", 3));
	sql("UPDATE managed_projects SET is_active = false WHERE key = 'ready'");
	LAPILLI_CHECK(!current("ready-client", "ready", 2));
}

LAPILLI_TEST("service token: 無効な呼び出し元・呼び出し先と、鍵の未設定") {
	auto& w = world();
	add_project("caller", Json{{"service_scopes", Json::array({"review-relay:write"})}});
	add_project("callee", Json::object());
	w.db.query("UPDATE managed_projects SET client_secret_hash = $1 WHERE key = 'caller'", {core::bcrypt::hash("caller-secret", 4)});
	const auto issue = [] { return post("/api/auth/service-token", Json{{"client_id", "caller-client"}, {"client_secret", "caller-secret"}, {"target_project_key", "callee"}}, "").status; };
	LAPILLI_CHECK_EQ(issue(), 200);
	sql("UPDATE managed_projects SET is_active = false WHERE key = 'callee'");
	LAPILLI_CHECK_EQ(issue(), 404);
	sql("UPDATE managed_projects SET is_active = true WHERE key = 'callee'; UPDATE managed_projects SET is_active = false WHERE key = 'caller'");
	LAPILLI_CHECK_EQ(issue(), 401);
	sql("UPDATE managed_projects SET is_active = true WHERE key = 'caller'");
	const auto keys = w.config.paseto;
	w.config.paseto.reset();
	LAPILLI_CHECK_EQ(issue(), 503);
	w.config.paseto = keys;
}

LAPILLI_TEST("scope の要る口は、今の宣言と今の資格情報で判断する") {
	auto& w = world();
	add_project("station", Json{{"service_scopes", Json::array({"onsite-mfa:submit", "auth-code:kiosk-exchange"})}});
	const auto station = project_token("station");
	const std::string venue = "/api/auth/venue-registration/", onsite = "/api/mfa/onsite/attestations";
	const Json attestation{{"attestation", "a.b"}};
	LAPILLI_CHECK_EQ(post(venue + "attestations", attestation, station).status, 403); // onsite-mfa:submit では足りない
	LAPILLI_CHECK_EQ(request(http::verb::get, venue + "status").status, 400);
	const auto malformed = post(onsite, Json{{"attestation", 1}}, station);
	LAPILLI_CHECK(malformed.status == 400 && malformed.error() == "invalid_format");
	LAPILLI_CHECK_EQ(post(onsite, attestation, project_token("station", 1)).status, 401);
	LAPILLI_CHECK_EQ(post(onsite, attestation, "").status, 401);
	add_project("station", Json{{"service_scopes", Json::array({"venue-registration:submit", "auth-code:kiosk-exchange"})}});
	LAPILLI_CHECK_EQ(post(onsite, attestation, station).status, 403);
	const auto wrong = post(venue + "attestations", Json{{"attestation", 1}}, station);
	LAPILLI_CHECK(wrong.status == 400 && wrong.error() == "invalid_format");

	// 会場の code の交換: 管理者の token では代われず、発行の後に失効した利用者は通らない。
	const auto subject = core::jwt::verify_hs256(w.token_for(bob), w.config.jwt_secret, core::now_ms() / 1000);
	const auto code = [&] { return Json{{"code", app::issue_auth_code(w.redis, Json{{"audience", "kiosk"}, {"projectKey", "station"}}, Json{{"sub", bob}, {"role", subject.at("role")}, {"authEpoch", subject.at("authEpoch")}, {"mfaRevision", subject.at("mfaRevision")}})}}; };
	auto body = code();
	LAPILLI_CHECK_EQ(post("/api/auth/code/exchange", body, "Bearer " + w.token_for(admin)).status, 401);
	LAPILLI_CHECK_EQ(post("/api/auth/code/exchange", body, station).status, 200);
	body = code();
	w.db.query("UPDATE users SET auth_epoch = auth_epoch + 1 WHERE id = $1", {bob});
	LAPILLI_CHECK_EQ(post("/api/auth/code/exchange", body, station).status, 401);

	// 道具の token に古い scope が残っていても、DB で外されていれば通らない。project の token も流用できない。
	const auto tool = app::random_uuid(), facility = app::random_uuid();
	w.db.query("INSERT INTO tool_clients (id, name, client_id, client_secret_hash, owner_user_id, scopes) VALUES ($1, 'T', $1::uuid::text, 'unused', $2, '[\"face-revocation:read\"]')", {tool, admin});
	const auto token = "Bearer " + core::jwt::sign_hs256(Json{{"sub", tool}, {"owner", admin}, {"scopes", Json::array({"face-revocation:read"})}, {"tokenType", "tool"}}, w.config.jwt_secret, core::now_ms() / 1000, 900);
	const auto read = [&](const std::string& authorization) { return request(http::verb::get, "/api/identity/face-revocations?facilityId=" + facility, {{"Authorization", authorization}}).status; };
	LAPILLI_CHECK(read(token) == 200 && read(station) == 403);
	w.db.query("UPDATE tool_clients SET scopes = '[]' WHERE id = $1", {tool});
	LAPILLI_CHECK_EQ(read(token), 403);
}

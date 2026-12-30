// Domain: service-link
// サービスの資格で呼ぶ操作を、サービス間の接続から動かす。今の口 (/ws/project と HTTP) と、結果も断り方も同じになること。

#include <algorithm>
#include <latch>

#include <boost/beast/websocket.hpp>

#include "app/command_util.hpp"
#include "core/paseto_keys.hpp"
#include "live_link_world.hpp"

using namespace cr;
using namespace cr::test;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

namespace {

constexpr std::uint16_t command_number = 0x0504;
const std::string school = "eeeeeeee-0000-4000-8000-000000000005";

const std::string hub = "https://alpha.example.test";

/** 遅い操作を止めておく門。 */
struct Gate {
	std::latch open{1};
	std::atomic<int> inside{0};
};
Gate& gate() {
	static Gate g;
	return g;
}

/** 成功なら "ok <JSON>"、失敗なら "<種類>[ retryable] <文言>"。 */
std::string shown(const std::string& code, bool retryable, const std::string& message) { return code + (retryable ? " retryable " : " ") + message; }

/** サービス間の接続で頼む。 */
std::string by_link(Service& service, const std::string& token, const std::string& module, const std::string& action, const Json& payload) {
	const auto answer = service.ask("cernere", command_number, token,
	                                Fields::object({{"module", module}, {"action", action}, {"payload", lapilli::json::stringify(payload)}}));
	if (answer.body) return "ok " + answer.body->at("result").as_string();
	if (!answer.refused) return "lost";
	if (answer.refused->code != 0x0508) return std::to_string(answer.refused->code - 0x0500);
	return shown(answer.refused->diagnostics.items().front().at("code").as_string(), answer.refused->retryable, answer.refused->message);
}

std::string project_token(const std::string& name) { return app::generate_project_token(world().config, "client-" + name, name, 0); }

/** /ws/project で頼む。 */
class ProjectSocket {
public:
	explicit ProjectSocket(const std::string& name) {
		socket_.next_layer().connect({asio::ip::make_address("127.0.0.1"), world().port});
		socket_.set_option(beast::websocket::stream_base::decorator(
		    [name](beast::websocket::request_type& request) { request.set(http::field::sec_websocket_protocol, "bearer, " + project_token(name)); }));
		socket_.handshake("127.0.0.1", "/ws/project");
	}
	std::string ask(const std::string& module, const std::string& action, const Json& payload) {
		socket_.write(asio::buffer(Json{{"type", "module_request"}, {"module", module}, {"action", action}, {"payload", payload}, {"request_id", 1}}.dump()));
		while (true) {
			beast::flat_buffer buffer;
			socket_.read(buffer);
			const auto message = lapilli::json::parse(beast::buffers_to_string(buffer.data()));
			if (!message.contains("request_id")) continue;
			if (message.at("type") == "module_response") return "ok " + lapilli::json::stringify(message.at("payload"));
			const auto& error = message.at("error");
			return shown(error.at("code").get<std::string>(), error.at("retryable").get<bool>(), message.at("message").get<std::string>());
		}
	}

private:
	asio::io_context io_;
	beast::websocket::stream<tcp::socket> socket_{io_};
};

/** HTTP で頼む。失敗は文言だけを比べる (種類は status で表す口なので)。 */
std::string by_http(const std::string& name, http::verb verb, const std::string& target, const Json& body = {}) {
	const auto reply = request(verb, target, {{"authorization", "Bearer " + project_token(name)}, {"content-type", "application/json"}}, body.is_null() ? "" : body.dump());
	return reply.status < 400 ? "ok " + lapilli::json::stringify(reply.body) : std::to_string(reply.status) + " " + reply.error();
}

/** alpha だけに、利用者のデータと、同意の一括の読み取りを許した登録から始める。 */
void prepare_projects() {
	reset();
	auto& db = world().db;
	db.query("UPDATE managed_projects SET schema_definition = $1::jsonb WHERE key = 'alpha'",
	         {Json{{"service_scopes", {"identity-roster:read", "passkey:export", "face-consent:read", "face-consent:revoke", "face-revocation:read"}},
	               {"hub_url", hub},
	               {"user_data", {{"columns", {{"nick", {{"type", "text"}, {"module", "core"}}}, {"tags", {{"type", "json"}, {"module", "team"}}}}}}}}
	              .dump()});
	db.exec_script("DROP TABLE IF EXISTS project_data_alpha; CREATE TABLE project_data_alpha(user_id uuid PRIMARY KEY, created_at timestamptz DEFAULT now(), "
	               "updated_at timestamptz DEFAULT now(), nick text, tags jsonb); DELETE FROM face_consents; DELETE FROM face_revocations;");
	db.query("INSERT INTO organizations (id, name, slug, created_by) VALUES ($1, 'School', 'school', $2) ON CONFLICT (id) DO NOTHING", {school, admin});
	db.query("INSERT INTO organization_members (organization_id, user_id, role) VALUES ($1, $2, 'maintainer') ON CONFLICT DO NOTHING", {school, alice});
}

/** Cernere を呼ぶ資格を持ったサービス。 */
struct Linked {
	explicit Linked(const std::string& name) : service(name, stage().keys.at(name)) {
		service.start_session();
		LAPILLI_CHECK(wait_until([&] { return service.session->open(); }));
		token = service.session->token_for("cernere").value_or("");
	}
	std::string ask(const std::string& module, const std::string& action, const Json& payload = Json::object()) { return by_link(service, token, module, action, payload); }
	Service service;
	std::string token;
};

} // namespace

World& cr::test::world() {
	static World w([](World& self) {
		prepare_link(self);
		self.project_dispatcher.add("test", "slow", [](app::ProjectCommandContext&, const Json&) {
			++gate().inside;
			gate().open.wait();
			return Json{{"done", true}};
		});
		self.project_dispatcher.add("test", "large", [](app::ProjectCommandContext&, const Json& p) { return Json(std::string(p.at("size").get<std::size_t>(), 'a')); });
	});
	return w;
}

LAPILLI_TEST("プロジェクトの操作は、/ws/project と同じ結果と、同じ失敗を返す") {
	prepare_projects();
	const auto running = stage().open();
	Linked alpha("alpha");
	ProjectSocket socket("alpha");
	const Json who{{"userId", alice}};
	auto write = who;
	write["data"] = Json{{"nick", "Nick"}, {"tags", {1.5, "緑", nullptr, 9007199254740991}}};
	for (const auto& [module, action, payload] : std::vector<std::tuple<std::string, std::string, Json>>{
	         {"managed_project", "set_user_data", write},
	         {"managed_project", "get_user_data", who},
	         {"managed_project", "list_user_data", Json{{"where", {{"nick", "Nick"}}}}},
	         {"managed_project", "list_registrations", Json::object()},
	         {"managed_project", "verify_token", Json{{"token", project_token("beta")}}},
	         {"managed_project", "verify_token", Json{{"token", "nothing"}}},
	         {"managed_project", "list_oauth_tokens", who},
	         {"managed_relay", "verify_challenge", Json{{"challenge", "x"}, {"claimedIssuer", "beta"}}},
	         {"managed_project", "delete_user_data", Json{{"userId", alice}, {"columns", {"nick"}}}},
	         {"managed_project", "get_user_data", Json{{"userId", alice}, {"targetProjectKey", "beta"}}},
	         {"managed_project", "get_user_data", Json::object()},
	         {"managed_project", "get_user_data", Json::array()},
	         {"profile", "get", who},
	         {"enterprise", "verify", Json{{"enterpriseToken", "ces_wrong"}}},
	         {"managed_project", "nothing", Json::object()},
	     }) {
		const auto expected = socket.ask(module, action, payload);
		LAPILLI_CHECK_EQ(alpha.ask(module, action, payload), expected);
	}
	LAPILLI_CHECK(alpha.ask("managed_project", "get_user_data", who).contains(R"("tags":[1.5,"緑",null,9007199254740991])"));
	LAPILLI_CHECK(alpha.ask("managed_project", "nothing").starts_with("unknown_command "));
}

LAPILLI_TEST("一括の読み取りと同意の取り消しは、HTTP と同じ結果で、scope の無いサービスは断る") {
	prepare_projects();
	const auto running = stage().open();
	Linked alpha("alpha"), beta("beta");
	const Json here{{"facilityId", school}};
	const std::string query = "?facilityId=" + school;
	const auto consent = [&] {
		world().db.query("INSERT INTO face_consents (id, user_id, facility_id, policy_version) VALUES (gen_random_uuid(), $1, $2, 'face-local-v1')", {alice, school});
	};
	consent();
	const std::vector<std::pair<std::string, std::string>> reads{
	    {"roster", "/api/identity/roster"}, {"passkey-export", "/api/auth/passkey/export"},
	    {"face-consents", "/api/identity/face-consents"}, {"face-revocations", "/api/identity/face-revocations"}};
	const auto compare = [&] {
		for (const auto& [action, target] : reads) {
			const auto expected = by_http("alpha", http::verb::get, target + query);
			LAPILLI_CHECK(expected.starts_with("ok "));
			LAPILLI_CHECK_EQ(alpha.ask("identity", action, here), expected);
			LAPILLI_CHECK(beta.ask("identity", action, here).starts_with("forbidden "));
		}
	};
	compare();
	const Json revoke{{"facilityId", school}, {"userId", alice}, {"revokedBy", alice}};
	LAPILLI_CHECK(beta.ask("identity", "face-consent/revoke", revoke).starts_with("forbidden "));
	LAPILLI_CHECK(alpha.ask("identity", "face-consent/revoke", revoke).contains(R"("revoked":1)"));
	LAPILLI_CHECK(alpha.ask("identity", "face-revocations", here).contains("withdrawn"));
	compare();
	LAPILLI_CHECK_EQ(alpha.ask("identity", "face-consent/policy"), by_http("alpha", http::verb::get, "/api/identity/face-consent/policy"));
	// 項目の形の誤りと、値に混ぜた区切り。
	LAPILLI_CHECK(alpha.ask("identity", "roster", Json{{"facilityId", 1}}).starts_with("invalid_request "));
	LAPILLI_CHECK(alpha.ask("identity", "roster", Json{{"facilityId", school + "&more=1"}}).starts_with("invalid_request "));
	LAPILLI_CHECK(alpha.ask("identity", "roster", Json::array()).starts_with("invalid_request "));
	// 利用者が自分で呼ぶ口は、サービスからは呼べない。
	for (const std::string action : {"face-consent", "face-consent/status", "withdraw", ""}) {
		const auto refused = alpha.ask("identity", action, here);
		LAPILLI_CHECK(refused.starts_with(action.empty() ? "3" : "not_found Unknown command"));
	}
}

LAPILLI_TEST("利用者のセッションの操作は、POST /api/auth/service と同じ結果と、同じ失敗を返す") {
	prepare_projects();
	const auto running = stage().open();
	Linked alpha("alpha");
	// alice が alpha に入った後の状態。
	const auto granted = world().db.query("INSERT INTO user_service_consents (user_id, subject_kind, subject_key, declaration_version, granted, denied) "
	                                      "VALUES ($1, 'project', 'alpha', 1, '[\"identity.basic\", \"user_data.module:core\", \"user_data.module:team\"]', '[]') ON CONFLICT (user_id, subject_kind, subject_key) "
	                                      "DO UPDATE SET revoked_at = NULL RETURNING " + app::cmd::iso("decided_at"), {alice});
	const auto epoch = core::require_integer<std::int64_t>(world().column(alice, "auth_epoch")), revision = core::require_integer<std::int64_t>(world().column(alice, "mfa_revision"));
	const auto grant = app::create_composite_grant(world().redis, Json{{"projectKey", "alpha"}, {"audience", hub}, {"subjectId", alice}, {"role", "general"},
	                                                                  {"source", {{"sub", alice}, {"role", "general"}, {"mfaRevision", revision}, {"authEpoch", epoch}}},
	                                                                  {"consentRevision", *granted.rows[0][0]}});
	const auto token = core::paseto::sign(*world().config.paseto, core::paseto::project_claims({grant, alice, "alpha", "general", "alice", hub}, core::now_ms(), app::random_uuid()));
	const Json session{{"projectToken", token}, {"sessionBinding", std::string(43, 'a')}};
	const auto bound = alpha.ask("service", "bind", session);
	LAPILLI_CHECK(bound.starts_with("ok ") && bound.contains(R"("projectKey":"alpha")"));
	LAPILLI_CHECK_EQ(alpha.ask("service", "check", session), by_http("alpha", http::verb::post, "/api/auth/service/check", session));
	LAPILLI_CHECK_EQ(alpha.ask("service", "revoke", session), R"(ok {"revoked":true})");
	LAPILLI_CHECK(alpha.ask("service", "check", session).starts_with("unauthenticated "));
	for (const std::string action : {"bind", "check", "revoke", "authorize", "consume", "delegate", "consume-delegation", "begin-upload", "identity-organizations", "nothing"}) {
		const auto expected = by_http("alpha", http::verb::post, "/api/auth/service/" + action, Json::object());
		const auto got = alpha.ask("service", action);
		LAPILLI_CHECK_EQ(got.substr(got.find(' ')), expected.substr(expected.find(' ')));
		LAPILLI_CHECK(!got.starts_with("ok"));
	}
}

LAPILLI_TEST("操作は Cernere 宛ての資格が要り、項目の形が違えば動かさない") {
	prepare_projects();
	const auto running = stage().open();
	Linked alpha("alpha");
	const auto refused = [&](const std::string& token, const Fields& params) {
		const auto answer = alpha.service.ask("cernere", command_number, token, params);
		return answer.refused ? answer.refused->code - 0x0500 : 0;
	};
	const auto good = Fields::object({{"module", "managed_project"}, {"action", "list_registrations"}});
	LAPILLI_CHECK_EQ(refused(alpha.token, good), 0); // payload は省ける
	LAPILLI_CHECK_EQ(refused("client-alpha:" + secret, good), 2);
	LAPILLI_CHECK_EQ(refused(alpha.service.session->token_for("beta").value_or(""), good), 2);
	LAPILLI_CHECK_EQ(refused(alpha.token, Fields::object({{"module", "managed_project"}})), 3);
	LAPILLI_CHECK_EQ(refused(alpha.token, Fields::object({{"module", "managed_project"}, {"action", "a\nb"}})), 3);
	LAPILLI_CHECK_EQ(refused(alpha.token, Fields::object({{"module", "managed_project"}, {"action", "list_registrations"}, {"payload", 1}})), 3);
	LAPILLI_CHECK_EQ(refused(alpha.token, Fields::object({{"module", "managed_project"}, {"action", "list_registrations"}, {"more", "1"}})), 3);
	LAPILLI_CHECK_EQ(refused(alpha.token, Fields::object({{"module", "managed_project"}, {"action", "list_registrations"}, {"payload", "{"}})), 8);
	// 世代が変わったら、一覧を読み直す前でも動かさない。
	world().db.query("UPDATE managed_projects SET credential_generation = credential_generation + 1 WHERE key = 'alpha'", {});
	LAPILLI_CHECK(!alpha.ask("managed_project", "list_registrations").starts_with("ok"));
	world().db.query("UPDATE managed_projects SET credential_generation = 0 WHERE key = 'alpha'", {});
}

LAPILLI_TEST("大きすぎる答えは断り、長い操作の間も、ほかのサービスはセッションを開ける") {
	prepare_projects();
	const auto running = stage().open();
	Linked alpha("alpha");
	LAPILLI_CHECK_EQ(alpha.ask("test", "large", Json{{"size", 900000}}).size(), std::size_t{900005});
	LAPILLI_CHECK(alpha.ask("test", "large", Json{{"size", 1100000}}).starts_with("too_large "));
	std::vector<std::jthread> callers;
	std::atomic<int> done{0};
	for (int i = 0; i < 12; ++i) {
		callers.emplace_back([&] { done += alpha.ask("test", "slow") == R"(ok {"done":true})" ? 1 : 0; });
	}
	const bool busy = wait_until([] { return gate().inside == 6; });
	Service beta("beta", stage().keys.at("beta"));
	const auto opened = beta.open_session();
	gate().open.count_down();
	callers.clear();
	LAPILLI_CHECK(busy);
	LAPILLI_CHECK_EQ(opened, "ok");
	LAPILLI_CHECK_EQ(done.load(), 12);
}

LAPILLI_TEST("世代の変更中も旧資格での操作を拒否し、別のサービスと再接続後の操作は通す") {
	prepare_projects();
	const auto running = stage().open();
	Linked alpha("alpha"), beta("beta");
	const Json payload{{"size", 1}};
	LAPILLI_CHECK(alpha.ask("test", "large", payload).starts_with("ok"));
	for (int i = 0; i < 4; ++i) {
		const auto cuts = alpha.service.cuts.load();
		world().db.query("UPDATE managed_projects SET credential_generation=credential_generation+1 WHERE key='alpha'", {});
		LAPILLI_CHECK(!alpha.ask("test", "large", payload).starts_with("ok"));
		LAPILLI_CHECK(wait_until([&] { return alpha.service.cuts.load() > cuts && alpha.service.session->open(); }));
		LAPILLI_CHECK(!alpha.ask("test", "large", payload).starts_with("ok"));
		LAPILLI_CHECK(beta.ask("test", "large", payload).starts_with("ok"));
		alpha.token = alpha.service.session->token_for("cernere").value_or("");
		LAPILLI_CHECK(alpha.ask("test", "large", payload).starts_with("ok"));
	}
}

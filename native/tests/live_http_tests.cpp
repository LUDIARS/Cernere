// Domain: authentication
#include <atomic>
#include "self_recovery_samples.hpp"
#include "device_proof_samples.hpp"
#include "venue_signup_samples.hpp"
#include "app/onsite.hpp"
#include <openssl/evp.h>
#include "kiosk_sample.hpp"
#include "recovery_sample.hpp"
#include "signup_samples.hpp"
#include "webauthn_samples.hpp"
#include "app/passkey.hpp"
// POST /api/auth/:action を端から端まで (実際の Postgres / Redis、127.0.0.1 の C++ サーバ、Beast のクライアント):
// register / login (tool・project・廃止した方式) / refresh (ローテーションと再提示の検出) / logout、
// 失敗の数え上げ (credential-rate-limit)、未移植の action と知らない action、壊れた本文。

#include <filesystem>
#include <future>
#include <mutex>
#include <regex>

#include <boost/asio/connect.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>

#include "app/auth_code.hpp"
#include "app/auth_http.hpp"
#include "app/mfa.hpp"
#include "app/config.hpp"
#include "app/consent_flow.hpp"
#include "app/dispatch.hpp"
#include "app/session_registry.hpp"
#include "app/session_store.hpp"
#include "app/user_session.hpp"
#include "app/ws_server.hpp"
#include "core/bcrypt.hpp"
#include "core/integer.hpp"
#include "core/openssl_bytes.hpp"
#include "core/secret_box.hpp"
#include "core/paseto_keys.hpp"
#include "portus/paseto.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"
#include "io/migrate.hpp"
#include "io/pg.hpp"
#include "io/redis.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/test/check.hpp"
#include "live_env.hpp"

using namespace cr;
namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
using tcp = asio::ip::tcp;
using Json = lapilli::json::Json;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

namespace {

const std::string user_a = "aaaaaaaa-0000-4000-8000-000000000001";
const std::string user_b = "bbbbbbbb-0000-4000-8000-000000000002";
const std::string user_f = "ffffffff-0000-4000-8000-000000000003"; // user_a と連携 (番号 = user_a)
const std::string user_p = "eeeeeeee-0000-4000-8000-000000000006"; // 許可待ち
const std::string user_m = "dddddddd-0000-4000-8000-00000000000d"; // MFA の設定を変える
const std::string tool_id = "70000000-0000-4000-8000-000000000001";

std::string seed_bytes() {
	std::string s;
	for (int i = 1; i <= 32; ++i) s.push_back(static_cast<char>(i));
	return s;
}

struct World {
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
		config.jwt_secret = "live-http-secret";
		config.concordia_bind = app::Config::ConcordiaBind{app::random_uuid(), app::random_uuid(), "synthetic-site"};
		config.frontend_url = "http://localhost:5173";
		config.is_development = false;
		config.recovery_key = app::Config::RecoveryKey{"test",lapilli::crypto::random_bytes(32)};
		config.device_sessions_enabled = true;
		config.device_keys = app::Config::DeviceKeys{"fixture", lapilli::crypto::random_bytes(32),
		                                          lapilli::crypto::random_bytes(32), lapilli::crypto::random_bytes(32)};
		config.trusted_proxies.insert("127.0.0.1");
		config.paseto = core::paseto::Keyset{"v1", seed_bytes(), core::paseto::ed25519_public_from_seed(seed_bytes()), {}};
		config.paseto->verify_keys.push_back({"v1", config.paseto->public_key, true});
		redis.command({"FLUSHDB"});
		db.exec_script("DROP SCHEMA IF EXISTS public CASCADE; CREATE SCHEMA public;");
		const std::filesystem::path migrations = test::env_or_empty("CR_MIGRATIONS_DIR");
		io::run_migrations(db, migrations, [](const std::string&) {}, io::skipped_migrations_from(migrations, test::kFreshDbSkip));
		db.query("INSERT INTO users (id, login, display_name, role, access_status) VALUES ($1, 'pat', 'pat', 'general', 'pending')", {user_p});
		for (const auto& [id, login] : {std::pair{user_a, "alice"}, std::pair{user_b, "bob"}, std::pair{user_f, "alice-phone"}}) {
			db.query("INSERT INTO users (id, login, display_name, role, access_status) VALUES ($1, $2, $2, 'general', 'active')",
			         {id, std::string(login)});
		}
		db.query("UPDATE users SET email = 'alice@example.com', github_id = 42, google_scopes = '[\"openid\"]'::jsonb WHERE id = $1", {user_a});
		db.query("INSERT INTO account_federations (id, subject_id, primary_user_id) VALUES ('cccccccc-0000-4000-8000-000000000009', $1, $1)", {user_a});
		for (const auto& [u, via] : {std::pair{user_a, "founder"}, std::pair{user_f, "qr_new_device"}}) {
			db.query("INSERT INTO account_federation_members (federation_id, user_id, joined_via) VALUES ('cccccccc-0000-4000-8000-000000000009', $1, $2)",
			         {u, std::string(via)});
		}
		db.query("INSERT INTO passkeys (id, user_id, credential_id, public_key) VALUES (gen_random_uuid(), $1, 'cred-a', '\\x00'::bytea)", {user_a});
		db.query("INSERT INTO passkeys (id, user_id, credential_id, public_key, revoked_at) VALUES (gen_random_uuid(), $1, 'cred-b', '\\x00'::bytea, now())",
		         {user_b});
		db.query("INSERT INTO tool_clients (id, name, client_id, client_secret_hash, owner_user_id, scopes) "
		         "VALUES ($1, 'cli', 'tool-cli', $2, $3, '[\"read\",\"write\"]'::jsonb)",
		         {tool_id, core::bcrypt::hash("tool-secret", 4), user_a});
		db.query("INSERT INTO tool_clients (id, name, client_id, client_secret_hash, owner_user_id, is_active) "
		         "VALUES ('70000000-0000-4000-8000-000000000002', 'old', 'tool-old', $1, $2, false)",
		         {core::bcrypt::hash("tool-secret", 4), user_a});
		db.query("INSERT INTO tool_clients (id, name, client_id, client_secret_hash, owner_user_id) "
		         "VALUES ('70000000-0000-4000-8000-000000000003', 'probe', 'tool-probe', $1, $2)",
		         {core::bcrypt::hash("tool-probe-secret", 4), user_a});
		db.query("INSERT INTO managed_projects (key, storage_slug, name, client_id, client_secret_hash, credential_generation) "
		         "VALUES ('livetest-memoria', 'livetest_memoria', 'Memoria', 'proj-memoria', $1, 3)",
		         {core::bcrypt::hash("proj-secret", 4)});
		db.query("INSERT INTO managed_projects (key, storage_slug, name, client_id, client_secret_hash) "
		         "VALUES ('livetest-probe', 'livetest_probe', 'Probe', 'proj-probe', $1)",
		         {core::bcrypt::hash("probe-secret", 4)});
		db.query("UPDATE managed_projects SET schema_definition = '{\"service_scopes\":[\"notes:write\",\"memo:read\",\"memo:read\",\"Bad\",7]}'::jsonb "
		         "WHERE key = 'livetest-memoria'");
		db.query("INSERT INTO managed_projects (key, storage_slug, name, client_id, client_secret_hash, schema_definition) "
		         "VALUES ('livetest-onsite', 'livetest_onsite', 'Onsite', 'proj-onsite', $1, "
		         "'{\"onsite_mfa\":{\"required\":true,\"min_assurance\":\"staff\"}}'::jsonb)",
		         {core::bcrypt::hash("onsite-secret", 4)});
		// project-launch-credential: probe が launched / legacy の credential を発行できる。
		config.secret_key = core::secret_box::decode_key(std::string(32, 'k'));
		db.query("INSERT INTO managed_projects (key, storage_slug, name, client_id, client_secret_hash, credential_generation) "
		         "VALUES ('livetest-launched', 'livetest_launched', 'Launched', 'proj-launched', 'unused', 5), "
		         "('livetest-legacy', 'livetest_legacy', 'Legacy', 'proj-legacy', 'unused', 1)");
		db.query("INSERT INTO project_credential_issuers (target_project_key, issuer_project_key) "
		         "VALUES ('livetest-launched', 'livetest-probe'), ('livetest-legacy', 'livetest-probe'), "
		         "('livetest-memoria', 'livetest-onsite')");
		db.query("UPDATE project_credential_issuers SET is_active = false WHERE issuer_project_key = 'livetest-onsite'");
		db.query("INSERT INTO project_launch_credentials (id, target_project_key, issuer_project_key, launch_id, client_id, "
		         "client_secret_encrypted, credential_generation) VALUES (gen_random_uuid(), 'livetest-legacy', 'livetest-probe', "
		         "'11111111-1111-4111-8111-111111111111', 'proj-legacy', $1, 1)",
		         {core::secret_box::encrypt(*config.secret_key, std::string(40, 'L'))});
		// kiosk 用の authCode を交換できる project と、できない project。
		db.query("INSERT INTO managed_projects (key, storage_slug, name, client_id, client_secret_hash, schema_definition) VALUES "
		         "('livetest-kiosk', 'livetest_kiosk', 'Kiosk', 'proj-kiosk', 'unused', '{\"service_scopes\":[\"auth-code:kiosk-exchange\"]}'::jsonb)");
		sessions = std::make_unique<app::SessionStore>(redis, db, config);
		dispatcher = std::make_unique<app::Dispatcher>(db, *sessions, config);
		app::register_project_ws_commands(project_dispatcher);
		db.query("INSERT INTO users (id, login, display_name, email, role, access_status, password_hash) "
		         "VALUES ($1, 'mona', 'mona', 'mona@example.com', 'general', 'active', $2)",
		         {user_m, core::bcrypt::hash("mona-password", 4)});
		server = std::make_unique<app::WsServer>(
		    app::ServerDeps{config, db, redis, *sessions, *dispatcher, registry, projects, project_dispatcher});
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

	std::string project_token(const std::string& client_id, const std::string& key, std::int64_t generation) const {
		Json c = Json::object();
		c["sub"] = client_id;
		c["projectKey"] = key;
		c["credentialGeneration"] = generation;
		c["tokenType"] = "project";
		return core::jwt::sign_hs256(c, config.jwt_secret, core::now_ms() / 1000, 900);
	}

	/** 今の状態での authCode の subject。 */
	Json subject_of(const std::string& user) {
		const auto rows = db.query("SELECT role, auth_epoch, mfa_revision FROM users WHERE id = $1", {user});
		Json s = Json::object();
		s["sub"] = user;
		s["role"] = *rows.at(0, "role");
		s["authEpoch"] = cr::core::require_integer<std::int64_t>(*rows.at(0, "auth_epoch"));
		s["mfaRevision"] = cr::core::require_integer<std::int64_t>(*rows.at(0, "mfa_revision"));
		return s;
	}

	/** refresh_sessions に 1 行入れる。 */
	void add_refresh(const std::string& token, const std::string& user, std::int64_t epoch, const std::string& expires_sql,
	                 const std::optional<std::string>& authentication = std::nullopt) {
		db.query("INSERT INTO refresh_sessions (id, user_id, refresh_token, auth_epoch, expires_at, authentication) "
		         "VALUES (gen_random_uuid(), $1, $2, $3, " + expires_sql + ", $4::jsonb)",
		         {user, app::hash_refresh_token(token), std::to_string(epoch), authentication ? io::PgValue(*authentication) : io::PgValue()});
	}
};

World& world() {
	static World w;
	return w;
}

struct Reply {
	int status = 0;
	Json body;
	http::response<http::string_body> raw;
};

Reply request(http::verb verb, const std::string& target, const std::string& body, const std::string& authorization,
              const std::string& origin = {}, const std::string& action_proof = {},
              const std::string& cookie = {}, const std::string& rotation = {},
              const std::string& forwarded = {}, unsigned short port = 0) {
	asio::io_context ioc;
	tcp::socket s(ioc);
	s.connect(tcp::endpoint(asio::ip::make_address("127.0.0.1"), port ? port : world().port));
	http::request<http::string_body> req{verb, target, 11};
	req.set(http::field::host, "127.0.0.1");
	req.set(http::field::content_type, "application/json");
	req.set(http::field::user_agent, "live-http-tests");
	if (!authorization.empty()) req.set(http::field::authorization, authorization);
	if (!origin.empty()) req.set(http::field::origin, origin);
	if (!action_proof.empty()) req.set("x-cernere-action-proof", action_proof);
	if (!cookie.empty()) req.set(http::field::cookie, cookie);
	if (!rotation.empty()) req.set("x-cernere-rotation-id", rotation);
	if (!forwarded.empty()) req.set("cf-connecting-ip", forwarded);
	req.body() = body;
	req.prepare_payload();
	http::write(s, req);
	beast::flat_buffer buf;
	Reply r;
	http::read(s, buf, r.raw);
	r.status = static_cast<int>(r.raw.result_int());
	r.body = lapilli::json::try_parse(r.raw.body()).value_or(Json());
	return r;
}

Reply post(const std::string& target, const std::string& body, const std::string& authorization = {}) {
	return request(http::verb::post, target, body, authorization);
}

Reply get(const std::string& target, const std::string& authorization = {}) { return request(http::verb::get, target, "", authorization); }

std::string error_of(const Reply& r) { return r.body.is_object() && r.body.contains("error") ? r.body["error"].get<std::string>() : std::string(); }

} // namespace

LAPILLI_TEST("register and password login are retired (410), unknown actions") {
	auto r = post("/api/auth/register", R"({"email":"a@example.com","password":"x"})");
	LAPILLI_CHECK_EQ(r.status, 410);
	LAPILLI_CHECK_EQ(r.body.dump(), std::string(R"({"error":"login_method_retired","method":"password","message":"This sign-in method has been retired. Sign in with a passkey."})"));
	LAPILLI_CHECK_EQ(std::string(r.raw[http::field::cache_control]), std::string("no-store"));
	LAPILLI_CHECK_EQ(std::string(r.raw[http::field::access_control_allow_origin]), std::string("http://localhost:5173"));
	LAPILLI_CHECK_EQ(post("/api/auth/login", R"({"email":"a@example.com","password":"x"})").status, 410);
	// 壊れた本文は {} として読む (Node 版の parseBody と同じ) → 廃止した方式。
	LAPILLI_CHECK_EQ(post("/api/auth/login", "{not json").status, 410);
	LAPILLI_CHECK_EQ(post("/api/auth/login", "[1,2]").status, 410);
	r = post("/api/auth/nope", "{}");
	LAPILLI_CHECK_EQ(r.status, 404);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Unknown auth action: nope"));
	r = post("/api/auth/link", "{}");
	LAPILLI_CHECK_EQ(r.status, 401);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Unauthorized: No token provided"));
	// 2 階層以上の未移植の受け口は一般の 404。
	LAPILLI_CHECK_EQ(post("/api/auth/device/login", "{}").status, 404);
}

LAPILLI_TEST("tool login: client_credentials issues a tool token") {
	auto r = post("/api/auth/login", R"({"grant_type":"client_credentials","client_id":"tool-cli","client_secret":"tool-secret"})");
	LAPILLI_CHECK_EQ(r.status, 200);
	LAPILLI_CHECK_EQ(r.body["tokenType"].get<std::string>(), std::string("tool"));
	LAPILLI_CHECK_EQ(r.body["expiresIn"].get<int>(), 3600);
	LAPILLI_CHECK_EQ(r.body["client"].dump(),
	                 std::string(R"({"id":")") + tool_id + R"(","name":"cli","clientId":"tool-cli","ownerUserId":")" + user_a +
	                     R"(","scopes":["read","write"],"isActive":true})");
	const Json claims = core::jwt::verify_hs256(r.body["accessToken"].get<std::string>(), world().config.jwt_secret, core::now_ms() / 1000);
	core::jwt::check_tool_claims(claims);
	LAPILLI_CHECK_EQ(claims["exp"].get<std::int64_t>() - claims["iat"].get<std::int64_t>(), std::int64_t{3600});
	LAPILLI_CHECK(world().db.query("SELECT last_used_at FROM tool_clients WHERE id = $1", {tool_id}).at(0, "last_used_at").has_value());

	r = post("/api/auth/login", R"({"grant_type":"client_credentials","client_id":"tool-cli","client_secret":"wrong"})");
	LAPILLI_CHECK_EQ(r.status, 401);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Unauthorized: Invalid client credentials"));
	LAPILLI_CHECK_EQ(post("/api/auth/login", R"({"grant_type":"client_credentials","client_id":"tool-old","client_secret":"tool-secret"})").status, 401);
	LAPILLI_CHECK_EQ(post("/api/auth/login", R"({"grant_type":"client_credentials","client_id":"nobody","client_secret":"x"})").status, 401);
	r = post("/api/auth/login", R"({"grant_type":"client_credentials","client_id":"tool-cli"})");
	LAPILLI_CHECK_EQ(r.status, 400);
	LAPILLI_CHECK_EQ(error_of(r), std::string("client_id and client_secret are required"));
	// 型の違う値は無いものとして扱う (400)。
	LAPILLI_CHECK_EQ(post("/api/auth/login", R"({"grant_type":"client_credentials","client_id":"tool-cli","client_secret":42})").status, 400);
}

LAPILLI_TEST("tool login: 10 failures for one client from one source are refused even with the right secret") {
	for (int i = 0; i < 10; ++i) {
		LAPILLI_CHECK_EQ(post("/api/auth/login", R"({"grant_type":"client_credentials","client_id":"tool-probe","client_secret":"bad"})").status, 401);
	}
	const auto r = post("/api/auth/login", R"({"grant_type":"client_credentials","client_id":"tool-probe","client_secret":"tool-probe-secret"})");
	LAPILLI_CHECK_EQ(r.status, 429);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Rate limit exceeded. Please try again later."));
	LAPILLI_CHECK(world().redis.get("ratelimit:tool_login:fail:tool-probe:127.0.0.1").has_value());
	// 別の client_id の枠は使い切っていない。
	LAPILLI_CHECK_EQ(post("/api/auth/login", R"({"grant_type":"client_credentials","client_id":"tool-cli","client_secret":"tool-secret"})").status, 200);
}

LAPILLI_TEST("project login: project_credentials issues a project token with the credential generation") {
	auto r = post("/api/auth/login", R"({"grant_type":"project_credentials","client_id":"proj-memoria","client_secret":"proj-secret"})");
	LAPILLI_CHECK_EQ(r.status, 200);
	LAPILLI_CHECK_EQ(r.body["project"].dump(), std::string(R"({"key":"livetest-memoria","name":"Memoria","clientId":"proj-memoria","isActive":true})"));
	const Json claims = core::jwt::verify_hs256(r.body["accessToken"].get<std::string>(), world().config.jwt_secret, core::now_ms() / 1000);
	core::jwt::check_project_claims(claims);
	LAPILLI_CHECK_EQ(claims["sub"].get<std::string>(), std::string("proj-memoria"));
	LAPILLI_CHECK_EQ(claims["projectKey"].get<std::string>(), std::string("livetest-memoria"));
	LAPILLI_CHECK_EQ(claims["credentialGeneration"].get<int>(), 3);
	r = post("/api/auth/login", R"({"grant_type":"project_credentials","client_id":"proj-memoria","client_secret":"bad"})");
	LAPILLI_CHECK_EQ(r.status, 401);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Unauthorized: Invalid project credentials"));
	LAPILLI_CHECK_EQ(post("/api/auth/login", R"({"grant_type":"project_credentials"})").status, 400);
}

LAPILLI_TEST("project login: 10 failures for one client from one source are refused even with the right secret") {
	for (int i = 0; i < 10; ++i) {
		LAPILLI_CHECK_EQ(post("/api/auth/login", R"({"grant_type":"project_credentials","client_id":"proj-probe","client_secret":"bad"})").status, 401);
	}
	const auto r = post("/api/auth/login", R"({"grant_type":"project_credentials","client_id":"proj-probe","client_secret":"probe-secret"})");
	LAPILLI_CHECK_EQ(r.status, 429);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Rate limit exceeded. Please try again later."));
	LAPILLI_CHECK(world().redis.get("ratelimit:project_login:fail:proj-probe:127.0.0.1").has_value());
	// 別の client_id の枠は使い切っていない。
	LAPILLI_CHECK_EQ(post("/api/auth/login", R"({"grant_type":"project_credentials","client_id":"proj-memoria","client_secret":"proj-secret"})").status, 200);
}

LAPILLI_TEST("refresh accepts one of several simultaneous uses of the same token") {
	world().add_refresh("rt-alice-race", user_a, 0, "now() + interval '1 day'");
	std::vector<std::future<int>> answers;
	for (int i = 0; i < 6; ++i) {
		answers.push_back(std::async(std::launch::async, [] { return post("/api/auth/refresh", R"({"refreshToken":"rt-alice-race"})").status; }));
	}
	int accepted = 0, conflicts = 0;
	for (auto& answer : answers) {
		const int status = answer.get();
		accepted += status == 200 ? 1 : 0;
		conflicts += status == 409 ? 1 : 0;
	}
	LAPILLI_CHECK_EQ(accepted, 1);
	LAPILLI_CHECK_EQ(conflicts, 5);
	LAPILLI_CHECK_EQ(world().db.query("SELECT count(*)::text AS n FROM refresh_sessions WHERE user_id = $1 AND rotated_at IS NULL", {user_a}).at(0, "n"),
	                 std::optional<std::string>("1"));
	world().db.query("DELETE FROM refresh_sessions WHERE user_id = $1", {user_a});
}

LAPILLI_TEST("refresh rotates, and presenting the old token again revokes every session of the user") {
	world().add_refresh("rt-alice-1", user_a, 0, "now() + interval '1 day'");
	auto r = post("/api/auth/refresh", R"({"refreshToken":"rt-alice-1"})");
	LAPILLI_CHECK_EQ(r.status, 200);
	const std::string access = r.body["accessToken"].get<std::string>();
	const std::string next = r.body["refreshToken"].get<std::string>();
	LAPILLI_CHECK(app::is_uuid(next));
	const Json claims = app::verify_user_token(world().db, world().config, access, core::now_ms() / 1000);
	LAPILLI_CHECK_EQ(claims["sub"].get<std::string>(), user_a);
	LAPILLI_CHECK_EQ(claims["exp"].get<std::int64_t>() - claims["iat"].get<std::int64_t>(), std::int64_t{900});
	LAPILLI_CHECK(!claims.contains("deviceId"));
	const auto old_row = world().db.query("SELECT rotated_at FROM refresh_sessions WHERE refresh_token = $1", {app::hash_refresh_token("rt-alice-1")});
	LAPILLI_CHECK(old_row.at(0, "rotated_at").has_value());
	const auto new_row = world().db.query(
	    "SELECT (expires_at > now() + interval '29 days') AS long_enough, rotated_at FROM refresh_sessions WHERE refresh_token = $1",
	    {app::hash_refresh_token(next)});
	LAPILLI_CHECK_EQ(new_row.at(0, "long_enough"), std::optional<std::string>("t"));

	// 次の token はそのまま使える。
	r = post("/api/auth/refresh", "{\"refreshToken\":\"" + next + "\"}");
	LAPILLI_CHECK_EQ(r.status, 200);
	const std::string third = r.body["refreshToken"].get<std::string>();

	// 使った直後の再提示 → 断るだけで、ほかの session は残る。
	r = post("/api/auth/refresh", R"({"refreshToken":"rt-alice-1"})");
	LAPILLI_CHECK_EQ(r.status, 409);
	LAPILLI_CHECK_EQ(r.body["code"].get<std::string>(), std::string("refresh_conflict"));
	LAPILLI_CHECK(!r.body.contains("refreshToken"));
	LAPILLI_CHECK_EQ(world().db.query("SELECT count(*)::text AS n FROM refresh_sessions WHERE user_id = $1 AND rotated_at IS NULL", {user_a}).at(0, "n"),
	                 std::optional<std::string>("1"));

	// 時間がたってからの古い token の再提示 → 全失効。
	world().db.query("UPDATE refresh_sessions SET rotated_at = now() - interval '11 seconds' WHERE refresh_token = $1", {app::hash_refresh_token("rt-alice-1")});
	r = post("/api/auth/refresh", R"({"refreshToken":"rt-alice-1"})");
	LAPILLI_CHECK_EQ(r.status, 401);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Unauthorized: Refresh token reuse detected; all sessions revoked. Please sign in again."));
	LAPILLI_CHECK_EQ(world().db.query("SELECT count(*)::text AS n FROM refresh_sessions WHERE user_id = $1", {user_a}).at(0, "n"),
	                 std::optional<std::string>("0"));
	r = post("/api/auth/refresh", "{\"refreshToken\":\"" + third + "\"}");
	LAPILLI_CHECK_EQ(r.status, 401);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Unauthorized: Invalid or expired refresh token"));
}

LAPILLI_TEST("refresh refuses missing, expired, revoked-epoch and changed-authentication sessions") {
	auto r = post("/api/auth/refresh", "{}");
	LAPILLI_CHECK_EQ(r.status, 400);
	LAPILLI_CHECK_EQ(error_of(r), std::string("refreshToken is required"));
	LAPILLI_CHECK_EQ(post("/api/auth/refresh", R"({"refreshToken":"never-issued"})").status, 401);

	world().add_refresh("rt-bob-expired", user_b, 0, "now() - interval '1 minute'");
	r = post("/api/auth/refresh", R"({"refreshToken":"rt-bob-expired"})");
	LAPILLI_CHECK_EQ(r.status, 401);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Unauthorized: Invalid or expired refresh token"));

	world().add_refresh("rt-bob-epoch", user_b, 7, "now() + interval '1 day'");
	r = post("/api/auth/refresh", R"({"refreshToken":"rt-bob-epoch"})");
	LAPILLI_CHECK_EQ(r.status, 401);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Refresh session was revoked"));

	world().add_refresh("rt-bob-mfa", user_b, 0, "now() + interval '1 day'",
	                    std::string(R"({"authTime":1800000000,"authTimeMs":1800000000000,"amr":["pop","mfa"],"revision":5})"));
	r = post("/api/auth/refresh", R"({"refreshToken":"rt-bob-mfa"})");
	LAPILLI_CHECK_EQ(r.status, 401);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Authentication settings changed"));

	// 認証事実が今の revision と合っていれば、そのまま新しいトークンに載る。
	world().add_refresh("rt-bob-ok", user_b, 0, "now() + interval '1 day'",
	                    std::string(R"({"authTime":1800000000,"authTimeMs":1800000000000,"amr":["pop","mfa"],"revision":0})"));
	r = post("/api/auth/refresh", R"({"refreshToken":"rt-bob-ok"})");
	LAPILLI_CHECK_EQ(r.status, 200);
	const Json claims = app::verify_user_token(world().db, world().config, r.body["accessToken"].get<std::string>(), core::now_ms() / 1000);
	LAPILLI_CHECK_EQ(claims["authentication"]["amr"].dump(), std::string(R"(["pop","mfa"])"));
	const auto stored = world().db.query("SELECT authentication->>'authTimeMs' AS ms FROM refresh_sessions WHERE refresh_token = $1",
	                                     {app::hash_refresh_token(r.body["refreshToken"].get<std::string>())});
	LAPILLI_CHECK_EQ(stored.at(0, "ms"), std::optional<std::string>("1800000000000"));

	// 利用者が locked なら発行しない。
	world().db.query("UPDATE users SET access_status = 'locked' WHERE id = $1", {user_b});
	world().add_refresh("rt-bob-locked", user_b, 0, "now() + interval '1 day'");
	r = post("/api/auth/refresh", R"({"refreshToken":"rt-bob-locked"})");
	LAPILLI_CHECK_EQ(r.status, 401);
	LAPILLI_CHECK_EQ(error_of(r), std::string("This account is locked"));
	world().db.query("UPDATE users SET access_status = 'active' WHERE id = $1", {user_b});
}

LAPILLI_TEST("logout deletes the refresh session") {
	world().add_refresh("rt-logout", user_b, 0, "now() + interval '1 day'");
	auto r = post("/api/auth/logout", R"({"refreshToken":"rt-logout"})");
	LAPILLI_CHECK_EQ(r.status, 200);
	LAPILLI_CHECK_EQ(r.body.dump(), std::string(R"({"message":"Logged out"})"));
	LAPILLI_CHECK(world().db.query("SELECT 1 FROM refresh_sessions WHERE refresh_token = $1", {app::hash_refresh_token("rt-logout")}).empty());
	LAPILLI_CHECK_EQ(post("/api/auth/refresh", R"({"refreshToken":"rt-logout"})").status, 401);
	// token が無くても 200 (Node 版と同じ)。
	LAPILLI_CHECK_EQ(post("/api/auth/logout", "").status, 200);
}

LAPILLI_TEST("me (POST and GET): account flags, effective role and passkeys") {
	for (const bool use_get : {false, true}) {
		auto r = use_get ? get("/api/auth/me") : post("/api/auth/me", "");
		LAPILLI_CHECK_EQ(r.status, 401);
		LAPILLI_CHECK_EQ(error_of(r), std::string("Unauthorized: No token provided"));
		r = use_get ? get("/api/auth/me", "Bearer " + world().token_for(user_a)) : post("/api/auth/me", "", "Bearer " + world().token_for(user_a));
		LAPILLI_CHECK_EQ(r.status, 200);
		LAPILLI_CHECK_EQ(r.body.dump(),
		                 std::string(R"({"id":")") + user_a +
		                     R"(","name":"alice","email":null,"role":"general","hasGoogleAuth":false,"hasGitHubAuth":true,)"
		                     R"("hasDiscordAuth":false,"discordUsername":null,"hasPassword":false,"hasPasskey":true,"googleScopes":["openid"]})");
		// 失効したトークン (auth_epoch が違う)。
		r = use_get ? get("/api/auth/me", "Bearer " + world().token_for(user_a, 9)) : post("/api/auth/me", "", "Bearer " + world().token_for(user_a, 9));
		LAPILLI_CHECK_EQ(r.status, 401);
		LAPILLI_CHECK_EQ(error_of(r), std::string("User session was revoked"));
		r = use_get ? get("/api/auth/me", "Bearer garbage") : post("/api/auth/me", "", "Bearer garbage");
		LAPILLI_CHECK_EQ(r.status, 401);
		LAPILLI_CHECK_EQ(error_of(r), std::string("Invalid or expired token"));
	}
	// 失効したパスキーは数えない。
	const auto r = get("/api/auth/me", "Bearer " + world().token_for(user_b));
	LAPILLI_CHECK_EQ(r.body["hasPasskey"].get<bool>(), false);
	LAPILLI_CHECK_EQ(r.body["googleScopes"].dump(), std::string("[]"));
}

LAPILLI_TEST("verify: project token, user token (federation subject), invalid") {
	const auto login = post("/api/auth/login", R"({"grant_type":"project_credentials","client_id":"proj-memoria","client_secret":"proj-secret"})");
	const std::string project_token = login.body["accessToken"].get<std::string>();
	auto r = post("/api/auth/verify", "{\"token\":\"" + project_token + "\"}");
	LAPILLI_CHECK_EQ(r.status, 200);
	LAPILLI_CHECK_EQ(r.body.dump(), std::string(R"({"valid":true,"tokenType":"project","project":{"key":"livetest-memoria","name":"Memoria","clientId":"proj-memoria"}})"));
	// 連携した端末のトークン → 連携番号 (user_a) と主の名前。
	r = post("/api/auth/verify", "{\"token\":\"" + world().token_for(user_f) + "\"}");
	LAPILLI_CHECK_EQ(r.body.dump(),
	                 std::string(R"({"valid":true,"tokenType":"user","user":{"id":")") + user_a + R"(","name":"alice","email":null,"role":"general"}})");
	r = post("/api/auth/verify", "{\"token\":\"" + world().token_for(user_b) + "\"}");
	LAPILLI_CHECK_EQ(r.body["user"]["id"].get<std::string>(), user_b);
	LAPILLI_CHECK(r.body["user"]["email"].is_null());
	for (const std::string& bad : {std::string(R"({"token":"garbage"})"), std::string("{}"), std::string(R"({"token":42})"),
	                              "{\"token\":\"" + world().token_for(user_b, 3) + "\"}"}) {
		r = post("/api/auth/verify", bad);
		LAPILLI_CHECK_EQ(r.status, 200);
		LAPILLI_CHECK_EQ(r.body.dump(), std::string(R"({"valid":false})"));
	}
	// 止めた project のトークン。
	world().db.query("UPDATE managed_projects SET is_active = false WHERE key = 'livetest-memoria'");
	r = post("/api/auth/verify", "{\"token\":\"" + project_token + "\"}");
	LAPILLI_CHECK_EQ(r.body.dump(), std::string(R"({"valid":false})"));
	world().db.query("UPDATE managed_projects SET is_active = true WHERE key = 'livetest-memoria'");
	// 資格情報を出し直した (世代が進んだ) 後の古いトークン。
	world().db.query("UPDATE managed_projects SET credential_generation = credential_generation + 1 WHERE key = 'livetest-memoria'");
	r = post("/api/auth/verify", "{\"token\":\"" + project_token + "\"}");
	LAPILLI_CHECK_EQ(r.body.dump(), std::string(R"({"valid":false})"));
	world().db.query("UPDATE managed_projects SET credential_generation = credential_generation - 1 WHERE key = 'livetest-memoria'");
	r = post("/api/auth/verify", "{\"token\":\"" + project_token + "\"}");
	LAPILLI_CHECK_EQ(r.body["valid"].get<bool>(), true);
}

LAPILLI_TEST("public key endpoint lists the PASETO keys") {
	const auto r = get("/.well-known/cernere-public-key");
	LAPILLI_CHECK_EQ(r.status, 200);
	LAPILLI_CHECK_EQ(std::string(r.raw[http::field::cache_control]), std::string("public, max-age=600"));
	LAPILLI_CHECK_EQ(r.body.dump(), std::string(R"({"keys":[{"kid":"v1","alg":"EdDSA","public_key":"ebVWLo/mVPlAeLES6KmLp5AfhTrmlb7X4OORC60ElmQ=","current":true}]})"));
}

LAPILLI_TEST("service-token: PASETO service token from the declared scopes") {
	auto r = post("/api/auth/service-token",
	              R"({"client_id":"proj-memoria","client_secret":"proj-secret","target_project_key":" livetest-probe "})");
	LAPILLI_CHECK_EQ(r.status, 200);
	LAPILLI_CHECK_EQ(r.body["tokenType"].get<std::string>(), std::string("service"));
	LAPILLI_CHECK_EQ(r.body["subject"].get<std::string>(), std::string("livetest_memoria"));
	LAPILLI_CHECK_EQ(r.body["audience"].get<std::string>(), std::string("livetest_probe"));
	LAPILLI_CHECK_EQ(r.body["scope"].dump(), std::string(R"(["memo:read","notes:write"])"));
	LAPILLI_CHECK_EQ(r.body["expiresIn"].get<int>(), 900);
	LAPILLI_CHECK_EQ(r.body["alg"].get<std::string>(), std::string("EdDSA"));
	const Json claims = core::paseto::verify(*world().config.paseto, r.body["accessToken"].get<std::string>(), "livetest_probe", core::now_ms());
	LAPILLI_CHECK_EQ(claims["kind"].get<std::string>(), std::string("service"));
	LAPILLI_CHECK_EQ(claims["kid"].get<std::string>(), std::string("v1"));

	r = post("/api/auth/service-token", R"({"client_id":"proj-memoria","client_secret":"proj-secret"})");
	LAPILLI_CHECK_EQ(r.status, 400);
	LAPILLI_CHECK_EQ(error_of(r), std::string("client_id, client_secret, and target_project_key are required"));
	r = post("/api/auth/service-token", R"({"client_id":"proj-memoria","client_secret":"nope","target_project_key":"livetest-probe"})");
	LAPILLI_CHECK_EQ(r.status, 401);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Invalid project credentials"));
	r = post("/api/auth/service-token", R"({"client_id":"proj-memoria","client_secret":"proj-secret","target_project_key":"missing"})");
	LAPILLI_CHECK_EQ(r.status, 404);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Target project 'missing' not found or inactive"));
	r = post("/api/auth/service-token", R"({"client_id":"proj-onsite","client_secret":"onsite-secret","target_project_key":"livetest-probe"})");
	LAPILLI_CHECK_EQ(r.status, 403);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Project 'livetest-onsite' declares no service_scopes"));
}

LAPILLI_TEST("project-token: PASETO user_for_project token for the federation subject") {
	const std::string bearer = "Bearer " + world().token_for(user_f);
	auto r = post("/api/auth/project-token", R"({"project_key":"livetest-memoria","hub_url":" https://hub.example.com "})", bearer);
	LAPILLI_CHECK_EQ(r.status, 200);
	LAPILLI_CHECK_EQ(r.body["tokenType"].get<std::string>(), std::string("user_for_project"));
	LAPILLI_CHECK_EQ(r.body["userId"].get<std::string>(), user_a); // 連携番号
	LAPILLI_CHECK_EQ(r.body["displayName"].get<std::string>(), std::string("alice")); // 主の名前
	LAPILLI_CHECK_EQ(r.body["audience"].get<std::string>(), std::string("https://hub.example.com"));
	LAPILLI_CHECK_EQ(r.body["expiresIn"].get<int>(), 900);
	const Json claims = core::paseto::verify_project_token(*world().config.paseto, r.body["accessToken"].get<std::string>(),
	                                                       "https://hub.example.com", core::now_ms());
	LAPILLI_CHECK_EQ(claims["sub"].get<std::string>(), user_a);
	LAPILLI_CHECK_EQ(claims["projectKey"].get<std::string>(), std::string("livetest-memoria"));
	// project_id でも受ける (後方互換)。
	LAPILLI_CHECK_EQ(post("/api/auth/project-token", R"({"project_id":"livetest-memoria","hub_url":"https://hub.example.com"})", bearer).status, 200);

	r = post("/api/auth/project-token", R"({"project_key":"livetest-memoria"})", bearer);
	LAPILLI_CHECK_EQ(r.status, 400);
	LAPILLI_CHECK_EQ(error_of(r), std::string("hub_url is required for project-token (HS256 fallback removed; aud is mandatory)"));
	r = post("/api/auth/project-token", R"({"hub_url":"https://hub.example.com"})", bearer);
	LAPILLI_CHECK_EQ(r.status, 400);
	LAPILLI_CHECK_EQ(error_of(r), std::string("project_key is required"));
	r = post("/api/auth/project-token", R"({"project_key":"nope","hub_url":"https://hub.example.com"})", bearer);
	LAPILLI_CHECK_EQ(r.status, 404);
	LAPILLI_CHECK_EQ(error_of(r), std::string("project 'nope' not found or inactive"));
	LAPILLI_CHECK_EQ(post("/api/auth/project-token", R"({"project_key":"livetest-memoria","hub_url":"https://h"})").status, 401);
	// 許可待ちの利用者には出さない。
	r = post("/api/auth/project-token", R"({"project_key":"livetest-memoria","hub_url":"https://h"})", "Bearer " + world().token_for(user_p));
	LAPILLI_CHECK_EQ(r.status, 403);
	LAPILLI_CHECK_EQ(r.body["code"].get<std::string>(), std::string("approval_required"));
	// 現地確認 MFA を宣言した project は、この版では確認を飛ばさずに断る。
	r = post("/api/auth/project-token", R"({"project_key":"livetest-onsite","hub_url":"https://h"})", bearer);
	LAPILLI_CHECK_EQ(r.status, 503);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Internal server error"));
}

// verify の枠 (60 回 / 60 秒) を使い切るので最後に置く。
LAPILLI_TEST("verify is rate limited per source") {
	world().redis.command({"DEL", "ratelimit:verify:127.0.0.1"});
	int limited = 0;
	for (int i = 0; i < 61; ++i) {
		if (post("/api/auth/verify", R"({"token":"garbage"})").status == 429) ++limited;
	}
	LAPILLI_CHECK_EQ(limited, 1);
}

namespace {

std::string launch_body(const std::string& client_secret, const std::string& target, const std::string& launch_id,
                        const std::string& target_secret) {
	Json b = Json::object();
	b["client_id"] = "proj-probe";
	b["client_secret"] = client_secret;
	b["target_project_key"] = target;
	b["launch_id"] = launch_id;
	b["target_client_secret"] = target_secret;
	return b.dump();
}

} // namespace

LAPILLI_TEST("project-launch-credential: validation, issuer credentials and grants") {
	auto& w = world();
	const std::string secret(32, 's');
	const std::string launch = "22222222-2222-4222-9222-222222222222";
	auto r = post("/api/auth/project-launch-credential", R"({"client_id":"proj-probe"})");
	LAPILLI_CHECK_EQ(r.status, 400);
	LAPILLI_CHECK_EQ(error_of(r),
	                 std::string("client_id, client_secret, target_project_key, launch_id, and target_client_secret are required"));
	r = post("/api/auth/project-launch-credential", launch_body("wrong", "livetest-launched", launch, secret));
	LAPILLI_CHECK_EQ(r.status, 401);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Invalid project credentials"));
	// 認証の後で検証する (Node 版と同じ順)。
	r = post("/api/auth/project-launch-credential", launch_body("probe-secret", "livetest-launched", "not-a-uuid", secret));
	LAPILLI_CHECK_EQ(r.status, 400);
	LAPILLI_CHECK_EQ(error_of(r), std::string("launch_id must be a UUID"));
	r = post("/api/auth/project-launch-credential",
	         launch_body("probe-secret", "livetest-launched", "22222222-2222-6222-9222-222222222222", secret)); // 版 6
	LAPILLI_CHECK_EQ(error_of(r), std::string("launch_id must be a UUID"));
	r = post("/api/auth/project-launch-credential", launch_body("probe-secret", "   ", launch, secret));
	LAPILLI_CHECK_EQ(error_of(r), std::string("target_project_key is required"));
	r = post("/api/auth/project-launch-credential", launch_body("probe-secret", "livetest-launched", launch, std::string(31, 's')));
	LAPILLI_CHECK_EQ(error_of(r), std::string("target_client_secret must be at least 32 characters"));
	r = post("/api/auth/project-launch-credential", launch_body("probe-secret", "livetest-launched", launch, secret));
	LAPILLI_CHECK_EQ(r.status, 400);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Cernere has no admin user for the launched service"));
	w.db.query("INSERT INTO users (id, login, display_name, role, access_status) "
	           "VALUES ('cccccccc-0000-4000-8000-0000000000ad', 'launch-admin', 'launch-admin', 'admin', 'active')");
	// 許可の無い組み合わせ (無効にした許可を含む) は 403、target が無ければ 404。
	r = post("/api/auth/project-launch-credential", launch_body("probe-secret", "livetest-memoria", launch, secret));
	LAPILLI_CHECK_EQ(r.status, 403);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Project \"livetest-probe\" may not issue credentials for \"livetest-memoria\""));
	w.db.query("UPDATE managed_projects SET is_active = false WHERE key = 'livetest-launched'");
	r = post("/api/auth/project-launch-credential", launch_body("probe-secret", "livetest-launched", launch, secret));
	LAPILLI_CHECK_EQ(r.status, 404);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Target project not found"));
	w.db.query("UPDATE managed_projects SET is_active = true WHERE key = 'livetest-launched'");
}

LAPILLI_TEST("project-launch-credential: issue, idempotent retry, rotation closes older connections, supersede") {
	auto& w = world();
	const std::string secret_a(40, 'a');
	const std::string secret_b(40, 'b');
	const std::string launch_a = "33333333-3333-4333-a333-333333333333";
	const std::string launch_b = "44444444-4444-4444-b444-444444444444";
	int closed = 0;
	w.projects.add("livetest-launched", "proj_old", "proj-launched", 5, [&] { ++closed; });

	auto r = post("/api/auth/project-launch-credential", launch_body("probe-secret", "livetest-launched", launch_a, secret_a));
	LAPILLI_CHECK_EQ(r.status, 201);
	LAPILLI_CHECK(r.body["targetProjectKey"] == "livetest-launched");
	LAPILLI_CHECK(r.body["launchId"] == launch_a);
	LAPILLI_CHECK(r.body["clientId"] == "proj-launched");
	LAPILLI_CHECK(r.body["adminUserIds"] == Json::array({"cccccccc-0000-4000-8000-0000000000ad"}));
	LAPILLI_CHECK(r.body["idempotent"] == false);
	const std::string issued_at = r.body["issuedAt"].get<std::string>();
	LAPILLI_CHECK_EQ(issued_at.size(), std::size_t{24});
	LAPILLI_CHECK_EQ(closed, 1);
	auto mp = w.db.query("SELECT credential_generation, client_secret_hash FROM managed_projects WHERE key = 'livetest-launched'");
	LAPILLI_CHECK(mp.at(0, "credential_generation") == std::optional<std::string>("6"));
	LAPILLI_CHECK(core::bcrypt::compare(secret_a, *mp.at(0, "client_secret_hash")));
	// 発行した secret で target として login できる。
	auto login = post("/api/auth/login", R"({"grant_type":"project_credentials","client_id":"proj-launched","client_secret":")" +
	                                         secret_a + "\"}");
	LAPILLI_CHECK_EQ(login.status, 200);

	// 同じ launch_id と secret の再送は同じ結果 (世代は進まない)。違う secret は 409。
	r = post("/api/auth/project-launch-credential", launch_body("probe-secret", "livetest-launched", launch_a, secret_a));
	LAPILLI_CHECK_EQ(r.status, 201);
	LAPILLI_CHECK(r.body["idempotent"] == true);
	LAPILLI_CHECK(r.body["issuedAt"] == issued_at);
	r = post("/api/auth/project-launch-credential", launch_body("probe-secret", "livetest-launched", launch_a, secret_b));
	LAPILLI_CHECK_EQ(r.status, 409);
	LAPILLI_CHECK_EQ(error_of(r), std::string("launch_id was already used with a different credential"));
	mp = w.db.query("SELECT credential_generation FROM managed_projects WHERE key = 'livetest-launched'");
	LAPILLI_CHECK(mp.at(0, "credential_generation") == std::optional<std::string>("6"));

	// 新しい launch で入れ替わり、前の launch は superseded。
	r = post("/api/auth/project-launch-credential", launch_body("probe-secret", "livetest-launched", launch_b, secret_b));
	LAPILLI_CHECK_EQ(r.status, 201);
	LAPILLI_CHECK(r.body["idempotent"] == false);
	r = post("/api/auth/project-launch-credential", launch_body("probe-secret", "livetest-launched", launch_a, secret_a));
	LAPILLI_CHECK_EQ(r.status, 409);
	LAPILLI_CHECK_EQ(error_of(r), std::string("launch credential has already been superseded"));
	const auto rows = w.db.query(
	    "SELECT count(*) FILTER (WHERE revoked_at IS NULL) AS active, count(*) AS total, "
	    "count(client_secret_encrypted) AS encrypted FROM project_launch_credentials WHERE target_project_key = 'livetest-launched'");
	LAPILLI_CHECK(rows.at(0, "active") == std::optional<std::string>("1"));
	LAPILLI_CHECK(rows.at(0, "total") == std::optional<std::string>("2"));
	LAPILLI_CHECK(rows.at(0, "encrypted") == std::optional<std::string>("0"));
	w.projects.remove("livetest-launched", "proj_old");
}

LAPILLI_TEST("project-launch-credential: a legacy encrypted row matches by decryption and is upgraded to a hash") {
	auto& w = world();
	const std::string launch = "11111111-1111-4111-8111-111111111111";
	auto r = post("/api/auth/project-launch-credential", launch_body("probe-secret", "livetest-legacy", launch, std::string(40, 'X')));
	LAPILLI_CHECK_EQ(r.status, 409);
	r = post("/api/auth/project-launch-credential", launch_body("probe-secret", "livetest-legacy", launch, std::string(40, 'L')));
	LAPILLI_CHECK_EQ(r.status, 201);
	LAPILLI_CHECK(r.body["idempotent"] == true);
	const auto row = w.db.query(
	    "SELECT client_secret_hash, client_secret_encrypted FROM project_launch_credentials WHERE target_project_key = 'livetest-legacy'");
	LAPILLI_CHECK(!row.at(0, "client_secret_encrypted").has_value());
	LAPILLI_CHECK(core::bcrypt::compare(std::string(40, 'L'), row.at(0, "client_secret_hash").value_or("")));
	// 2 回目からは hash で照合する。
	r = post("/api/auth/project-launch-credential", launch_body("probe-secret", "livetest-legacy", launch, std::string(40, 'L')));
	LAPILLI_CHECK_EQ(r.status, 201);
}

namespace {

const std::string pkce_verifier = "verifier-0123456789-0123456789-0123456789-abc";

std::string pkce_challenge(const std::string& verifier) {
	return lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(verifier));
}

} // namespace

LAPILLI_TEST("exchange/self: Cernere's own origin exchanges a cernere code once for a token pair") {
	auto& w = world();
	const std::string origin = "http://localhost:5173";
	Json binding = Json{{"audience", "cernere"}, {"origin", origin}, {"codeChallenge", pkce_challenge(pkce_verifier)}};
	// 保存されたメールアドレスがあっても、応答の欄は空。
	w.db.query("UPDATE users SET email = 'bob@example.com' WHERE id = $1", {user_b});
	const std::string code = app::issue_auth_code(w.redis, binding, w.subject_of(user_b));
	const std::string body = Json{{"code", code}, {"code_verifier", pkce_verifier}}.dump();
	// 他の origin・origin なしは 401 (code はまだ使われない)。
	auto r = request(http::verb::post, "/api/auth/exchange/self", body, "", "https://evil.example");
	LAPILLI_CHECK_EQ(r.status, 401);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Invalid or expired auth code"));
	LAPILLI_CHECK_EQ(post("/api/auth/exchange/self", body).status, 401);
	r = request(http::verb::post, "/api/auth/exchange/self", body, "", origin);
	LAPILLI_CHECK_EQ(r.status, 200);
	LAPILLI_CHECK(r.body["user"]["id"] == user_b);
	LAPILLI_CHECK(r.body["user"]["role"] == "general");
	LAPILLI_CHECK(r.body["user"].contains("email") && r.body["user"]["email"].is_null());
	LAPILLI_CHECK(r.body["refreshToken"].is_string());
	LAPILLI_CHECK_EQ(std::string(r.raw[http::field::cache_control]), std::string("no-store"));
	const auto claims = core::jwt::verify_hs256(r.body["accessToken"].get<std::string>(), w.config.jwt_secret, core::now_ms() / 1000);
	LAPILLI_CHECK(claims["sub"] == user_b);
	// refresh session ができていて、使える。
	auto refreshed = post("/api/auth/refresh", Json{{"refreshToken", r.body["refreshToken"]}}.dump());
	LAPILLI_CHECK_EQ(refreshed.status, 200);
	// 2 回目は 401 (使い切り)。
	LAPILLI_CHECK_EQ(request(http::verb::post, "/api/auth/exchange/self", body, "", origin).status, 401);

	// 違う verifier は 401 で、code も消える。
	const std::string code2 = app::issue_auth_code(w.redis, binding, w.subject_of(user_b));
	const std::string wrong = Json{{"code", code2}, {"code_verifier", pkce_verifier + "x"}}.dump();
	LAPILLI_CHECK_EQ(request(http::verb::post, "/api/auth/exchange/self", wrong, "", origin).status, 401);
	LAPILLI_CHECK_EQ(request(http::verb::post, "/api/auth/exchange/self", Json{{"code", code2}, {"code_verifier", pkce_verifier}}.dump(), "", origin).status, 401);

	// 発行後に失効 (auth_epoch) したら 401。
	const std::string code3 = app::issue_auth_code(w.redis, binding, w.subject_of(user_b));
	w.db.query("UPDATE users SET auth_epoch = auth_epoch + 1 WHERE id = $1", {user_b});
	r = request(http::verb::post, "/api/auth/exchange/self", Json{{"code", code3}, {"code_verifier", pkce_verifier}}.dump(), "", origin);
	LAPILLI_CHECK_EQ(r.status, 401);
	LAPILLI_CHECK_EQ(error_of(r), std::string("User session was revoked"));
}

LAPILLI_TEST("code/exchange: kiosk codes need a project token declaring auth-code:kiosk-exchange") {
	auto& w = world();
	const std::string kiosk = "Bearer " + w.project_token("proj-kiosk", "livetest-kiosk", 0);
	const Json binding = Json{{"audience", "kiosk"}, {"projectKey", "livetest-kiosk"}};
	auto r = post("/api/auth/code/exchange", R"({"code":"x"})");
	LAPILLI_CHECK_EQ(r.status, 401);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Unauthorized: missing bearer token"));
	// scope を宣言していない project は 403、admin でない利用者は 403。
	r = post("/api/auth/code/exchange", R"({"code":"x"})", "Bearer " + w.project_token("proj-probe", "livetest-probe", 0));
	LAPILLI_CHECK_EQ(r.status, 403);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Forbidden: scope auth-code:kiosk-exchange is required"));
	r = post("/api/auth/code/exchange", R"({"code":"x"})", "Bearer " + w.token_for(user_a));
	LAPILLI_CHECK_EQ(r.status, 403);
	// 世代の違う project token は 401。
	r = post("/api/auth/code/exchange", R"({"code":"x"})", "Bearer " + w.project_token("proj-kiosk", "livetest-kiosk", 1));
	LAPILLI_CHECK_EQ(error_of(r), std::string("Unauthorized: project credential is inactive or rotated"));
	r = post("/api/auth/code/exchange", "{oops", kiosk);
	LAPILLI_CHECK_EQ(r.status, 400);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Invalid JSON"));
	r = post("/api/auth/code/exchange", R"({"code":7})", kiosk);
	LAPILLI_CHECK_EQ(error_of(r), std::string("code is required"));

	const std::string code = app::issue_auth_code(w.redis, binding, w.subject_of(user_a));
	r = post("/api/auth/code/exchange", Json{{"code", code}}.dump(), kiosk);
	LAPILLI_CHECK_EQ(r.status, 200);
	LAPILLI_CHECK(r.body["userId"] == user_a);
	LAPILLI_CHECK(r.body["expiresIn"] == 900);
	LAPILLI_CHECK(!r.body.contains("refreshToken"));
	LAPILLI_CHECK_EQ(std::string(r.raw[http::field::pragma]), std::string("no-cache"));
	LAPILLI_CHECK_EQ(post("/api/auth/code/exchange", Json{{"code", code}}.dump(), kiosk).status, 401);
	// 他の project 向けの kiosk code・service code は通らない。
	const std::string other = app::issue_auth_code(w.redis, Json{{"audience", "kiosk"}, {"projectKey", "livetest-memoria"}}, w.subject_of(user_a));
	LAPILLI_CHECK_EQ(post("/api/auth/code/exchange", Json{{"code", other}}.dump(), kiosk).status, 401);
	// 許可待ちの利用者は 403。
	const std::string pending = app::issue_auth_code(w.redis, binding, w.subject_of(user_p));
	r = post("/api/auth/code/exchange", Json{{"code", pending}}.dump(), kiosk);
	LAPILLI_CHECK_EQ(r.status, 403);
	LAPILLI_CHECK(r.body["code"] == "approval_required");
}

namespace {

// 今の auth_epoch / mfa_revision でのトークン (MFA の変更で前のトークンは失効する)。
std::string current_token(const std::string& user) {
	auto& w = world();
	const auto rows = w.db.query("SELECT auth_epoch, mfa_revision, role FROM users WHERE id = $1", {user});
	Json c = Json::object();
	c["sub"] = user;
	c["role"] = *rows.at(0, "role");
	c["authEpoch"] = cr::core::require_integer<std::int64_t>(*rows.at(0, "auth_epoch"));
	c["mfaRevision"] = cr::core::require_integer<std::int64_t>(*rows.at(0, "mfa_revision"));
	c["tokenType"] = "user_access";
	return "Bearer " + core::jwt::sign_hs256(c, w.config.jwt_secret, core::now_ms() / 1000, 900);
}

Reply mfa(const std::string& action, const Json& body, const std::string& auth = {}) {
	return post("/api/auth/mfa/" + action, body.dump(), auth);
}

std::int64_t current_step() { return core::now_ms() / 1000 / 30; }

} // namespace

LAPILLI_TEST("mfa: status without mail fields, password re-authentication, TOTP enrollment, MFA-gated management") {
	auto& w = world();
	auto r = get("/api/auth/mfa/status", current_token(user_m));
	LAPILLI_CHECK_EQ(r.status, 200);
	LAPILLI_CHECK_EQ(std::string(r.raw[http::field::cache_control]), std::string("no-store"));
	LAPILLI_CHECK(r.body["mfaEnabled"] == false);
	LAPILLI_CHECK(r.body["hasPassword"] == true);
	LAPILLI_CHECK(r.body["totpAvailable"] == true);
	for (const char* gone : {"hasEmail", "emailEnabled", "emailMfaAvailable"}) LAPILLI_CHECK(!r.body.contains(gone));
	LAPILLI_CHECK(r.body["smsAvailable"] == false);
	LAPILLI_CHECK_EQ(get("/api/auth/mfa/status").status, 401);
	LAPILLI_CHECK_EQ(error_of(get("/api/auth/mfa/status")), std::string("User authentication required"));

	// パスワードでの再認証。違えば 403。
	r = mfa("manage/begin", Json{{"password", "wrong"}}, current_token(user_m));
	LAPILLI_CHECK_EQ(r.status, 403);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Re-enter your password or verify a registered passkey"));
	// 前にメールの要素を登録した利用者。保存された設定は書き換えず、使える方式にも数えない。
	w.db.query("UPDATE users SET mfa_methods = '[\"email\"]' WHERE id = $1", {user_m});
	const std::string token1 = current_token(user_m);
	r = mfa("manage/begin", Json{{"password", "mona-password"}}, token1);
	LAPILLI_CHECK_EQ(r.status, 200);
	const std::string management1 = r.body["managementToken"].get<std::string>();
	// 管理券は発行したトークンに結び付く (別のトークンでは使えない)。
	std::this_thread::sleep_for(std::chrono::milliseconds(1100));
	r = mfa("totp/setup", Json{{"managementToken", management1}}, current_token(user_m));
	LAPILLI_CHECK_EQ(r.status, 401);
	LAPILLI_CHECK_EQ(error_of(r), std::string("MFA challenge does not match this operation"));

	// メールの要素と確認番号の送信は無い。
	for (const char* gone : {"email/setup", "email/enable", "email/disable", "send-code", "manage/send-code"}) {
		LAPILLI_CHECK_EQ(mfa(gone, Json{{"managementToken", management1}}, token1).status, 404);
	}

	// TOTP: setup は同じ券の間は同じ秘密鍵を返す。
	r = mfa("totp/setup", Json{{"managementToken", management1}}, token1);
	LAPILLI_CHECK_EQ(r.status, 200);
	const std::string secret = r.body["secret"].get<std::string>();
	LAPILLI_CHECK(r.body["provisioningUri"].get<std::string>().find("otpauth://totp/Cernere%3Amona?secret=" + secret) == 0);
	LAPILLI_CHECK(mfa("totp/setup", Json{{"managementToken", management1}}, token1).body["secret"] == secret);
	r = mfa("totp/enable", Json{{"managementToken", management1}, {"code", "12345"}}, token1);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Invalid Authenticator code"));
	const std::int64_t step = current_step();
	w.db.query("INSERT INTO refresh_sessions (auth_epoch, id, user_id, refresh_token, expires_at) "
	           "VALUES (0, gen_random_uuid(), $1, 'mona-refresh', now() + interval '1 day')", {user_m});
	r = mfa("totp/enable", Json{{"managementToken", management1}, {"code", app::totp_code_at(secret, step)}}, token1);
	LAPILLI_CHECK_EQ(r.status, 200);
	LAPILLI_CHECK(r.body["updated"] == true);
	// 要素を変えたら refresh session を消し、mfa_revision が進んで前のトークンは使えない。券は使い切り。
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM refresh_sessions WHERE user_id = $1", {user_m}).empty());
	LAPILLI_CHECK_EQ(get("/api/auth/mfa/status", token1).status, 401);
	LAPILLI_CHECK_EQ(mfa("totp/enable", Json{{"managementToken", management1}, {"code", app::totp_code_at(secret, step)}}, token1).status, 401);
	const auto row = w.db.query("SELECT totp_secret, totp_enabled, mfa_methods::text AS m, mfa_revision FROM users WHERE id = $1", {user_m});
	LAPILLI_CHECK(row.at(0, "totp_secret")->rfind("v1:", 0) == 0); // 保存は secret-box の暗号文
	LAPILLI_CHECK(row.at(0, "totp_enabled") == std::optional<std::string>("t"));
	LAPILLI_CHECK(lapilli::json::parse(*row.at(0, "m")) == Json::array({"email", "totp"}));
	LAPILLI_CHECK(row.at(0, "mfa_revision") == std::optional<std::string>("1"));
	r = get("/api/auth/mfa/status", current_token(user_m));
	LAPILLI_CHECK(r.body["methods"] == Json::array({"totp"}));

	// MFA が有効なら、管理の開始はパスワードの後に MFA を求める。
	const std::string token2 = current_token(user_m);
	r = mfa("manage/begin", Json{{"password", "mona-password"}}, token2);
	LAPILLI_CHECK_EQ(r.status, 200);
	LAPILLI_CHECK(r.body["mfaRequired"] == true);
	LAPILLI_CHECK(r.body["mfaMethods"] == Json::array({"totp"}));
	const std::string challenge = r.body["mfaToken"].get<std::string>();
	LAPILLI_CHECK_EQ(error_of(mfa("manage/verify", Json{{"mfaToken", challenge}, {"method", "email"}, {"code", "123456"}}, token2)), std::string("Invalid MFA request"));
	w.db.query("UPDATE users SET totp_last_step = NULL WHERE id = $1", {user_m});
	r = mfa("manage/verify", Json{{"mfaToken", challenge}, {"method", "totp"}, {"code", app::totp_code_at(secret, current_step())}}, token2);
	LAPILLI_CHECK_EQ(r.status, 200);
	LAPILLI_CHECK(!r.body["managementToken"].get<std::string>().empty());

	// 使った step は 2 度目に通らない。
	r = mfa("manage/begin", Json{{"password", "mona-password"}}, token2);
	const std::string again = r.body["mfaToken"].get<std::string>();
	r = mfa("manage/verify", Json{{"mfaToken", again}, {"method", "totp"}, {"code", app::totp_code_at(secret, step)}}, token2);
	LAPILLI_CHECK_EQ(r.status, 401);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Invalid or already used Authenticator code. Wait for the next code."));

	// MFA のコードはログインに使えない。券と番号が正しくてもトークンは出ない。
	const app::MfaUser mu = app::load_mfa_user(w.db, user_m);
	const std::string rest = app::issue_mfa_ticket(w.redis, Json{{"userId", user_m}, {"snapshot", app::mfa_snapshot(mu)}, {"purpose", "rest"},
	                                                             {"binding", nullptr}, {"projectKey", nullptr},
	                                                             {"mfaRevision", mu.mfa_revision}, {"onsite", nullptr}});
	for (const char* path : {"/api/auth/mfa/verify", "/api/auth/composite/mfa-verify"}) {
		r = post(path, Json{{"mfaToken", rest}, {"method", "totp"}, {"code", app::totp_code_at(secret, step + 1)}}.dump());
		LAPILLI_CHECK_EQ(r.status, 410);
		LAPILLI_CHECK(r.body == Json({{"error", "login_method_retired"}, {"method", "mfa"},
		                              {"message", "This sign-in method has been retired. Sign in with a passkey."}}));
	}
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM refresh_sessions WHERE user_id = $1", {user_m}).empty());
}

LAPILLI_TEST("mfa: attempt limits, malformed requests, settings change invalidates tickets, non-onsite ticket is 400 and invalid proof is 403") {
	auto& w = world();
	const app::MfaUser mu = app::load_mfa_user(w.db, user_m);
	const std::string token = current_token(user_m);
	const auto verify = [&token](const Json& body) { return mfa("manage/verify", body, token); };
	Json record = Json{{"userId", user_m}, {"snapshot", app::mfa_snapshot(mu)}, {"purpose", "manage"}, {"binding", app::http_action_binding(token.substr(7))},
	                   {"projectKey", nullptr}, {"mfaRevision", mu.mfa_revision}, {"onsite", nullptr}};
	// 1 枚の券で間違えられるのは 5 回まで。
	const std::string t = app::issue_mfa_ticket(w.redis, record);
	int unauthorized = 0;
	for (int i = 0; i < 5; ++i) {
		if (verify(Json{{"mfaToken", t}, {"method", "totp"}, {"code", "999999"}}).status == 401) ++unauthorized;
	}
	LAPILLI_CHECK_EQ(unauthorized, 5);
	auto r = verify(Json{{"mfaToken", t}, {"method", "totp"}, {"code", "999999"}});
	LAPILLI_CHECK_EQ(r.status, 429);
	LAPILLI_CHECK_EQ(error_of(r), std::string("MFA attempt limit reached. Please wait before retrying."));

	// 形の誤り。
	LAPILLI_CHECK_EQ(error_of(post("/api/auth/mfa/manage/verify", "{nope")), std::string("Invalid JSON"));
	LAPILLI_CHECK_EQ(error_of(verify(Json{{"mfaToken", t}, {"extra", true}})), std::string("Invalid MFA request"));
	LAPILLI_CHECK_EQ(error_of(verify(Json{{"mfaToken", t}})), std::string("MFA method is required"));
	LAPILLI_CHECK_EQ(error_of(verify(Json{{"mfaToken", "mfa_short"}, {"method", "totp"}})), std::string("MFA challenge is invalid or expired"));
	LAPILLI_CHECK_EQ(post("/api/auth/mfa/nope", "{}").status, 404);
	// 中身の壊れた券は 401。
	const std::string broken = "mfa_" + std::string(43, 'B');
	w.redis.set_ex("mfa-ticket:" + lapilli::crypto::sha256_hex(broken), R"({"userId":"x"})", 60);
	LAPILLI_CHECK_EQ(error_of(verify(Json{{"mfaToken", broken}, {"method", "totp"}, {"code", "123456"}})), std::string("MFA challenge is invalid"));

	// 券を出した後に設定が変わったら 409。
	const std::string t2 = app::issue_mfa_ticket(w.redis, record);
	w.db.query("UPDATE users SET email = 'mona2@example.com' WHERE id = $1", {user_m});
	r = verify(Json{{"mfaToken", t2}, {"method", "totp"}, {"code", "123456"}});
	LAPILLI_CHECK_EQ(r.status, 409);
	LAPILLI_CHECK_EQ(error_of(r), std::string("Authentication settings changed. Start again."));
	w.db.query("UPDATE users SET email = 'mona@example.com' WHERE id = $1", {user_m});

	// 現地確認を要求しない券は開始できない。
	r = mfa("onsite/start", Json{{"mfaToken", t}});
	LAPILLI_CHECK_EQ(r.status, 400);
	r = request(http::verb::post, "/api/auth/mfa/manage/begin", "{}", current_token(user_m), "", "proof-from-passkey");
	LAPILLI_CHECK_EQ(r.status, 403);
}

LAPILLI_TEST("action proof: opaque, short-lived, bound to the operation and consumed atomically") {
	auto &redis = world().redis;
	app::ActionTarget target{user_b, "ws:" + app::random_uuid(), "managed_project.delete", "project-1"};
	auto issued = app::issue_action_proof(redis, target);
	auto proof = issued.at("proof").get<std::string>();
	LAPILLI_CHECK(issued.at("expiresIn") == 300 && proof.size() == 43);
	auto key = "action-proof:" + lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(proof));
	auto ttl = redis.command({"TTL", key}).integer;
	LAPILLI_CHECK(ttl > 295 && ttl <= 300);
	app::consume_action_proof(redis, proof, target);
	LAPILLI_CHECK(!redis.get(key));
	proof = app::issue_action_proof(redis, target).at("proof").get<std::string>();
	auto wrong = target;
	wrong.resource = "project-2";
	auto refused = [&](const app::ActionTarget &expected) {
		try {
			app::consume_action_proof(redis, proof, expected);
		} catch (const app::AppError &e) {
			return std::string(e.what());
		}
		return std::string();
	};
	LAPILLI_CHECK(refused(wrong) == "Action proof does not match this operation");
	LAPILLI_CHECK(refused(target) == "Action proof is missing, expired, or already used");
}

LAPILLI_TEST("WebAuthn HTTP: register, action, MFA, self login and destination binding") {
	auto &w = world();
	auto token = current_token(user_b);
	const Json sample = lapilli::json::parse(webauthn_samples).at(0);
	auto challenge = sample.at("challenge").get<std::string>();
	auto action = Json{{"action", "mfa.manage"}, {"resource", user_b}}.dump();
	LAPILLI_CHECK(post("/api/auth/action/begin", action, token).status == 403);
	LAPILLI_CHECK(post("/api/auth/action/begin", R"({"action":"service.operation","resource":"x"})", token).status ==
	              400);
	LAPILLI_CHECK(post("/api/auth/passkey/signup-begin", R"({"name":"unused"})").status == 400);
	auto begin = post("/api/auth/passkey/register-begin", "{}", token);
	LAPILLI_CHECK(begin.status == 200);
	auto reg = "passkey:challenge:reg:" + user_b;
	LAPILLI_CHECK(w.redis.get(reg) == begin.body.at("challenge").get<std::string>());
	// Substitute only the randomly issued challenge for the signed Node fixture.
	w.redis.set_ex(reg, challenge, 300);
	auto finish = [&](const char *fmt) {
		return post("/api/auth/passkey/register-finish",
		            Json{{"response", sample.at(fmt)}, {"nickname", " Phone "}}.dump(), token);
	};
	LAPILLI_CHECK(finish("other").status == 400);
	auto added = finish("packed");
	LAPILLI_CHECK(added.status == 201 && added.body.at("nickname") == "Phone");
	LAPILLI_CHECK(!w.redis.get(reg));
	LAPILLI_CHECK(post("/api/auth/passkey/register-begin", "{}", token).status == 403);
	LAPILLI_CHECK(post("/api/auth/passkey/list", "{}", token).body.at("items").size() == 1);
	auto start = post("/api/auth/action/begin", action, token);
	LAPILLI_CHECK(start.status == 200);
	auto ceremony = start.body.at("ceremonyId").get<std::string>();
	auto key = "action-auth:challenge:" + ceremony;
	auto pending = lapilli::json::parse(w.redis.get(key).value());
	LAPILLI_CHECK(pending.at("challenge") == start.body.at("options").at("challenge"));
	pending["challenge"] = challenge;
	w.redis.set_ex(key, pending.dump(), 300);
	auto body = Json{{"ceremonyId", ceremony}, {"response", sample.at("assertion")}}.dump();
	auto step = post("/api/auth/action/finish", body, token);
	LAPILLI_CHECK(step.status == 200 && !w.redis.get(key));
	auto proof = step.body.at("proof").get<std::string>();
	auto managed = request(http::verb::post, "/api/auth/mfa/manage/begin", "{}", token, "", proof);
	LAPILLI_CHECK(managed.status == 200 && managed.body.contains("managementToken"));
	auto login = post("/api/auth/passkey/login-begin", "{}");
	LAPILLI_CHECK(login.status == 200 && !login.body.at("options").contains("allowCredentials"));
	auto owner = login.body.at("challengeOwner").get<std::string>();
	key = "passkey:challenge:login:" + owner;
	auto record = lapilli::json::parse(w.redis.get(key).value());
	LAPILLI_CHECK(record.at("challenge") == login.body.at("options").at("challenge"));
	body = Json{{"challengeOwner", owner}, {"response", sample.at("assertion")}}.dump();
	auto wrong = record;
	wrong["intent"]["request"] = Json::object();
	w.redis.set_ex(key, wrong.dump(), 300);
	LAPILLI_CHECK(post("/api/auth/passkey/login-finish", body).status == 500 && !w.redis.get(key));
	// A separate registered fixture has its own counter.
	auto second = lapilli::json::parse(webauthn_samples).at(1);
	auto cose = lapilli::crypto::base64url_decode(second.at("cose").get<std::string>()).value();
	w.db.query(
	    "INSERT INTO passkeys(id,user_id,credential_id,public_key) VALUES($1,$2,$3,decode($4,'hex'))",
	    {app::random_uuid(), user_b, second.at("none").at("id").get<std::string>(), lapilli::crypto::to_hex(cose)});
	record["challenge"] = second.at("challenge");
	w.redis.set_ex(key, record.dump(), 300);
	body = Json{{"challengeOwner", owner}, {"response", second.at("assertion")}}.dump();
	auto logged = request(http::verb::post, "/api/auth/passkey/login-finish", body, "", "", "", "", "", "198.51.100.23");
	LAPILLI_CHECK(logged.status == 200 && !w.redis.get(key));
	LAPILLI_CHECK(logged.body.at("user").at("id").get<std::string>() == user_b && logged.body.contains("refreshToken"));
	// 接続元は履歴の列にだけ残り、画面への知らせに入る detail には入らない。
	const auto entry = w.db.query("SELECT ip,detail::text FROM security_events WHERE user_id=$1 AND kind='session.new' ORDER BY created_at DESC LIMIT 1", {user_b});
	LAPILLI_CHECK(entry.size() == 1 && entry.rows[0][0] == std::optional<std::string>("198.51.100.23") && !entry.rows[0][1]->contains("198.51"));
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM users WHERE id=$1 AND email IS NOT NULL", {user_b}).size() == 1 &&
	              logged.body.at("user").at("email").is_null());
	LAPILLI_CHECK(get("/api/auth/me", "Bearer " + logged.body.at("accessToken").get<std::string>()).status == 200);
	auto keys = post("/api/auth/passkey/list", "{}", token).body.at("items");
	LAPILLI_CHECK(keys.size() == 2);
	for (std::size_t i = 0; i < 2; ++i) {
		auto id = keys.at(i).at("id").get<std::string>();
		auto binding = app::http_action_binding(token.substr(7));
		auto deletion = app::issue_action_proof(w.redis, {user_b, binding, "passkey.delete", id});
		auto result = request(http::verb::post, "/api/auth/passkey/delete", Json{{"id", id}}.dump(), token, "",
		                      deletion.at("proof").get<std::string>());
		LAPILLI_CHECK(result.status == (i == 0 ? 200 : 409));
	}
	LAPILLI_CHECK(post("/api/auth/passkey/list", "{}", token).body.at("items").size() == 1);
}

LAPILLI_TEST("passkey login: an email address is neither used nor revealed") {
	const auto options = [](const char* body) {
		const auto result = post("/api/auth/passkey/login-begin", body);
		LAPILLI_CHECK_EQ(result.status, 200);
		auto out = result.body.at("options");
		out.erase("challenge");
		return out;
	};
	const auto plain = options("{}");
	LAPILLI_CHECK(options(R"({"email":"alice@example.com"})") == plain && options(R"({"email":"absent@example.org"})") == plain);
}

LAPILLI_TEST("consent: service viewer, browser origin, one-shot decisions and PKCE code") {
	auto &w = world();
	w.db.query(R"(INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition)
		VALUES('http-consent','http_consent','Consent service','http-consent-client','unused',
		'{"consent_mode":"off","composite_origins":["https://consent.example.test"],"profile_access":{"read":["bio"]}}'))");
	app::AuthDeps deps{w.db, *w.sessions, w.config};
	const std::string origin = "https://consent.example.test",
	                  path = "/api/consent/ticket?ticket=", decide = "/api/consent/decide";
	Json actor{{"userId", user_b}, {"displayName", "Bob"}, {"role", "general"}, {"email", nullptr}};
	Json binding{{"audience", "service"},
	             {"projectKey", "http-consent"},
	             {"origin", origin},
	             {"codeChallenge", pkce_challenge(pkce_verifier)}};
	auto ticket = [&](const std::string &channel, const Json &cont) {
		auto r = app::service_consent_gate(deps, actor, binding, channel, cont);
		LAPILLI_CHECK(r && r->at("consentRequired") == true);
		auto url = r->at("consentUrl").get<std::string>();
		auto id = url.substr(url.find("ticket=") + 7);
		auto key = "consent-ticket:" + pkce_challenge(id);
		auto ttl = w.redis.command({"TTL", key}).integer;
		LAPILLI_CHECK(ttl > 590 && ttl <= 600);
		return id;
	};
	auto token = current_token(user_b);
	auto id = ticket("browser", Json{{"kind", "redirect"}, {"url", origin + "/next?a=b#frag"}});
	LAPILLI_CHECK(get(path).status == 400);
	LAPILLI_CHECK(get(path + id).status == 401);
	LAPILLI_CHECK(request(http::verb::get, path + id, "", "", w.config.frontend_url).status == 200);
	auto denied =
	    request(http::verb::post, decide, Json{{"ticket", id}, {"decision", "deny"}}.dump(), "", w.config.frontend_url);
	LAPILLI_CHECK(denied.body.at("url") == origin + "/next?a=b&error=consent_denied");
	LAPILLI_CHECK(get(path + id, token).status == 404);
	// サービスへ戻るアドレスには、サービスが確かめる state が付く。形の違う state は付けない。
	const auto back = [&](const std::string &state) {
		const auto returning = ticket("browser", Json{{"kind", "redirect"}, {"url", origin + "/next?a=b&state=old"}, {"state", state}});
		return request(http::verb::post, decide, Json{{"ticket", returning}, {"decision", "deny"}}.dump(), "", w.config.frontend_url)
		    .body.at("url")
		    .get<std::string>();
	};
	const std::string sent(32, 's');
	LAPILLI_CHECK_EQ(back(sent), origin + "/next?a=b&state=" + sent + "&error=consent_denied");
	LAPILLI_CHECK_EQ(back("short"), origin + "/next?a=b&state=old&error=consent_denied");
	id = ticket("service", nullptr);
	LAPILLI_CHECK(request(http::verb::get, path + id, "", "", w.config.frontend_url).status == 401);
	LAPILLI_CHECK(get(path + id, current_token(user_m)).status == 403);
	auto view = get(path + id, token);
	LAPILLI_CHECK(view.status == 200 && view.body.at("satisfied") == false &&
	              view.body.at("view").at("recommended").size() == 1);
	auto grant = Json{{"ticket", id}, {"decision", "grant"}, {"recommended", Json::array({"profile.email"})}};
	LAPILLI_CHECK(post(decide, "{", token).status == 400);
	LAPILLI_CHECK(post(decide, grant.dump()).status == 401);
	w.db.query("UPDATE managed_projects SET schema_definition=schema_definition||'{\"signup_fields\":{}}' WHERE "
	           "key='http-consent'");
	LAPILLI_CHECK(post(decide, grant.dump(), token).status == 501);
	w.db.query(
	    "UPDATE managed_projects SET schema_definition=schema_definition-'signup_fields' WHERE key='http-consent'");
	w.db.query(
	    R"(UPDATE managed_projects SET schema_definition=schema_definition||'{"consent":{"version":1,"permissions":[]}}' WHERE key='http-consent')");
	LAPILLI_CHECK(post(decide, grant.dump(), token).status == 409);
	LAPILLI_CHECK(get(path + id, token).status == 200);
	w.db.query("UPDATE managed_projects SET schema_definition=schema_definition-'consent' WHERE key='http-consent'");
	auto reply = post(decide, grant.dump(), token);
	LAPILLI_CHECK(reply.status == 200 && reply.body.at("origin") == origin);
	auto code = reply.body.at("message").at("authCode").get<std::string>();
	auto data = app::consume_auth_code(w.redis, code, {"service", "http-consent", "", pkce_verifier});
	LAPILLI_CHECK(data && data->at("subject").at("sub") == user_b);
	LAPILLI_CHECK(post(decide, grant.dump(), token).status == 404);
	LAPILLI_CHECK(!app::service_consent_gate(deps, actor, binding, "service", nullptr));
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM consent_decisions WHERE subject_key='http-consent'").size() == 4);
	LAPILLI_CHECK(!w.db.query("SELECT 1 FROM user_data_optouts WHERE service_id='http-consent' AND "
	                          "category_key='consent:profile.bio'")
	                   .empty());
}

LAPILLI_TEST("consent ticket asks missing fields despite prior grant; invalid input keeps the ticket") {
	auto &w = world();
	auto fixture = lapilli::json::parse(signup_samples);
	auto def = fixture.at("definition");
	std::string origin = "https://form.example.test", key = "http-form";
	def["composite_origins"] = Json::array({origin});
	def["consent_mode"] = "off";
	w.db.query("INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition) "
	           "VALUES($1,'http_form','Form','http-form-client','unused',$2)",
	           {key, def.dump()});
	w.db.query("CREATE TABLE project_data_http_form(user_id uuid PRIMARY KEY,member_type text,name text,nickname "
	           "text,role_title text,department_name text,grade integer,company text,_deleted_columns jsonb,updated_at "
	           "timestamptz)");
	w.db.query(
	    R"(INSERT INTO user_service_consents(user_id,subject_kind,subject_key,declaration_version,granted,denied,fields_version,fields_seen)
 VALUES($1,'project',$2,0,'["identity.basic","user_data.module:profile"]','[]',2,$3))",
	    {user_b, key, fixture.at("seen").at("columns").dump()});
	app::AuthDeps deps{w.db, *w.sessions, w.config};
	Json actor{{"userId", user_b}, {"displayName", "Bob"}, {"role", "general"}, {"email", nullptr}};
	Json binding{{"audience", "service"},
	             {"projectKey", key},
	             {"origin", origin},
	             {"codeChallenge", pkce_challenge(pkce_verifier)}};
	auto blocked = app::service_consent_gate(deps, actor, binding, "service", nullptr);
	LAPILLI_CHECK(blocked.has_value());
	auto url = blocked->at("consentUrl").get<std::string>();
	auto id = url.substr(url.find("ticket=") + 7), token = current_token(user_b),
	     path = "/api/consent/ticket?ticket=" + id;
	auto show = get(path, token);
	LAPILLI_CHECK(show.status == 200 && show.body.at("satisfied") == true);
	LAPILLI_CHECK(show.body.at("signupFields").at("fields") == fixture.at("fields"));
	Json grant{{"decision", "grant"}, {"ticket", id}, {"recommended", Json::array({"user_data.module:profile"})}};
	auto send = [&](int i) {
		grant["fields"] = fixture.at("records").at(i).at("input");
		return post("/api/consent/decide", grant.dump(), token);
	};
	auto invalid = send(1);
	LAPILLI_CHECK(invalid.status == 422 && invalid.body.at("code") == "signup_fields_invalid");
	LAPILLI_CHECK(invalid.body.at("fieldErrors") == fixture.at("records").at(1).at("output").at("errors"));
	LAPILLI_CHECK(get(path, token).status == 200);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM consent_decisions WHERE subject_key=$1", {key}).empty());
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM project_data_http_form").empty());
	auto answer = send(2);
	LAPILLI_CHECK(answer.status == 200 && answer.body.at("message").contains("authCode"));
	LAPILLI_CHECK(get(path, token).status == 404);
	LAPILLI_CHECK(
	    !w.db.query(
	             "SELECT 1 FROM project_data_http_form WHERE user_id=$1 AND name='N' AND grade=2 AND company IS NULL",
	             {user_b})
	         .empty());
	LAPILLI_CHECK(!w.db.query("SELECT 1 FROM user_service_consents WHERE subject_key=$1 AND fields_version=3 AND "
	                          "jsonb_array_length(fields_seen)=7",
	                          {key})
	                   .empty());
	LAPILLI_CHECK(!app::service_consent_gate(deps, actor, binding, "service", nullptr));
}

LAPILLI_TEST("pairing: claim, candidate, approval with proof and one-time promotion") {
	auto &w = world();
	auto uid = app::random_uuid();
	w.db.query(
	    "INSERT INTO users(id,login,display_name,role,access_status) VALUES($1,'pairing','Pairing','general','active')",
	    {uid});
	auto token = current_token(uid);
	auto sample = lapilli::json::parse(webauthn_samples).at(2);
	auto rejected = post("/api/auth/passkey/device-link", "{}", token).body;
	auto rejected_id = Json{{"pairingId", rejected.at("pairingId")}}.dump();
	LAPILLI_CHECK(post("/api/auth/passkey/device-pairing-reject", rejected_id, token).body.at("rejected") == true);
	LAPILLI_CHECK(post("/api/auth/passkey/device-pairing-status", rejected_id, token).body.at("state") == "rejected");
	auto create = post("/api/auth/passkey/device-link", "{}", token);
	LAPILLI_CHECK(create.status == 200 && create.body.at("expiresIn") == 180);
	auto url = create.body.at("url").get<std::string>();
	auto id = create.body.at("pairingId").get<std::string>();
	auto start = Json{{"token", url.substr(url.find("#t=") + 3)}}.dump();
	auto begin = post("/api/auth/passkey/device-register-begin", start);
	LAPILLI_CHECK(begin.status == 200 && begin.body.at("account").at("label") == "Pairing");
	LAPILLI_CHECK(post("/api/auth/passkey/device-register-begin", start).status == 401);
	auto cid = begin.body.at("ceremonyId").get<std::string>(), key = "passkey:pairing-ceremony:" + cid;
	auto ceremony = lapilli::json::parse(w.redis.get(key).value());
	LAPILLI_CHECK(ceremony.at("userId") == uid && ceremony.at("pairingId") == id &&
	              ceremony.at("challenge") == begin.body.at("options").at("challenge"));
	ceremony["challenge"] = sample.at("challenge");
	w.redis.set_ex(key, ceremony.dump(), 300);
	auto result = post("/api/auth/passkey/device-register-finish",
	                   Json{{"ceremonyId", cid}, {"response", sample.at("packed")}}.dump());
	LAPILLI_CHECK(result.status == 202 && result.body.at("pending") == true && !w.redis.get(key));
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM passkeys WHERE user_id=$1", {uid}).empty());
	auto status = [&]() {
		return post("/api/auth/passkey/device-pairing-status", Json{{"pairingId", id}}.dump(), token).body;
	};
	auto pending = status();
	LAPILLI_CHECK(pending.at("state") == "candidate" && !pending.contains("matchCode"));
	auto code = result.body.at("matchCode").get<std::string>();
	auto approval = [&](const std::string &number, bool proof) {
		std::string credential;
		if (proof)
			credential = app::issue_action_proof(w.redis, {uid, app::http_action_binding(token.substr(7)),
			                                               "passkey.pairing_approve",
			                                               pending.at("approvalResource").get<std::string>()})
			                 .at("proof")
			                 .get<std::string>();
		return request(http::verb::post, "/api/auth/passkey/device-pairing-approve",
		               Json{{"pairingId", id}, {"matchCode", number}}.dump(), token, "", credential);
	};
	LAPILLI_CHECK(approval(code, false).status == 403);
	LAPILLI_CHECK(approval(code == "0000" ? "0001" : "0000", true).body.at("code") == "pairing_match_mismatch");
	LAPILLI_CHECK(approval(code, true).status == 200 && status().at("state") == "approved");
	LAPILLI_CHECK(approval(code, true).status == 409);
	LAPILLI_CHECK(
	    w.db.query("SELECT 1 FROM passkeys WHERE user_id=$1 AND discoverable AND revoked_at IS NULL", {uid}).size() ==
	    1);
	const std::string origin = "http://localhost:5173";
	auto login = post("/api/auth/passkey/login-begin", "{}");
	auto owner = login.body.at("challengeOwner").get<std::string>();
	auto login_key = "passkey:challenge:login:" + owner;
	auto record = lapilli::json::parse(w.redis.get(login_key).value());
	record["challenge"] = sample.at("challenge");
	w.redis.set_ex(login_key, record.dump(), 300);
	auto issued =
	    request(http::verb::post, "/api/auth/passkey/login-finish",
	            Json{{"challengeOwner", owner}, {"response", sample.at("assertion")}, {"deviceSession", true}}.dump(),
	            "", origin);
	LAPILLI_CHECK(issued.status == 200 && issued.body.at("deviceSession") == true &&
	              issued.body.at("refreshToken") == "");
	auto initial = std::string(issued.raw[http::field::set_cookie]);
	LAPILLI_CHECK(initial.starts_with("__Host-cernere-device=cdt1.") &&
	              initial.contains("; Path=/; Secure; HttpOnly; SameSite=Strict; Max-Age="));
	auto old = initial.substr(0, initial.find(';'));
	auto rotate = [&](std::string cookie, std::string rotation) {
		return request(http::verb::post, "/api/auth/device/session", "{}", "", origin, "", cookie, rotation);
	};
	auto rotation = app::random_uuid();
	auto fresh = rotate(old, rotation);
	LAPILLI_CHECK(fresh.status == 200);
	auto updated = std::string(fresh.raw[http::field::set_cookie]);
	auto current = updated.substr(0, updated.find(';'));
	LAPILLI_CHECK(old != current &&
	              std::string(rotate(old, rotation).raw[http::field::set_cookie]).starts_with(current + ";"));
	LAPILLI_CHECK(rotate(current, app::random_uuid()).status == 200);
	auto conflict = rotate(old, app::random_uuid());
	LAPILLI_CHECK(conflict.status == 409 && conflict.body.at("code") == "DEVICE_ROTATION_CONFLICT" &&
	              conflict.raw[http::field::set_cookie].empty());
	auto bearer = "Bearer " + fresh.body.at("accessToken").get<std::string>();
	auto list = post("/api/auth/device/list", "{}", bearer);
	LAPILLI_CHECK(list.status == 200 && list.body.at("devices").at(0).at("deviceId") == fresh.body.at("deviceId"));
	auto logout = request(http::verb::post, "/api/auth/device/logout", "{}", "", origin, "", old);
	LAPILLI_CHECK(logout.status == 200 && std::string(logout.raw[http::field::set_cookie]).ends_with("Max-Age=0"));
	LAPILLI_CHECK(post("/api/auth/device/list", "{}", bearer).status == 401);
	LAPILLI_CHECK(rotate(current, rotation).body.at("code") == "DEVICE_CREDENTIAL_REVOKED");
}

LAPILLI_TEST("device: Origin, rotation header and missing credential; composite MFA is retired") {
	const std::string path = "/api/auth/device/session", origin = "http://localhost:5173";
	LAPILLI_CHECK(post(path, "{}").status == 403);
	LAPILLI_CHECK(request(http::verb::post, path, "{}", "", "https://example.org").status == 403);
	LAPILLI_CHECK(request(http::verb::post, path, "{}", "", origin).status == 400);
	LAPILLI_CHECK(request(http::verb::post, path, "{}", "", origin, "", "", "bad").status == 400);
	auto missing = request(http::verb::post, path, "{}", "", origin, "", "", app::random_uuid());
	LAPILLI_CHECK(missing.status == 401 && missing.body.at("code") == "DEVICE_CREDENTIAL_MISSING" &&
	              missing.raw[http::field::set_cookie].empty());
	LAPILLI_CHECK(post("/api/auth/device/revoke", "{}").status == 403);
	LAPILLI_CHECK(post("/api/auth/composite/login", "{}").status == 410);
	LAPILLI_CHECK(post("/api/auth/composite/mfa-verify", "{}").status == 410);
	LAPILLI_CHECK(post("/api/auth/composite/mfa-send-code", "{}").status == 404);
}

LAPILLI_TEST("recovery: operator grant, single-use ceremony, session and old key invalidation") {
	auto &w = world();
	auto uid = app::random_uuid(), admin = app::random_uuid(), id = app::random_uuid(), old = app::random_uuid();
	w.db.query(
	    "INSERT INTO users(id,login,display_name,role,access_status) "
	    "VALUES($1,'recovered','Recover','general','active'),($2,'recovery-admin','Recovery admin','admin','active')",
	    {uid, admin});
	w.db.query("INSERT INTO passkeys(id,user_id,credential_id,public_key) VALUES($1,$2,'recovery-old','unused')",
	           {old, uid});
	auto token = lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32));
	w.db.query("INSERT INTO "
	           "registration_grants(id,purpose,subject_user_id,created_by_user_id,revoke_all_existing_passkeys,token_"
	           "hash,expires_at,target_auth_epoch,issuer_auth_epoch,issuer_mfa_revision) "
	           "VALUES($1,'recover_user',$2,$3,true,$4,now()+interval '15 minutes',0,0,0)",
	           {id, uid, admin, lapilli::crypto::sha256_hex(token)});
	auto bearer = current_token(uid);
	Json p = {{"token", token}};
	auto begin = post("/api/auth/passkey/recovery-begin", p.dump());
	LAPILLI_CHECK(begin.status == 200 && begin.body.at("options").at("pubKeyCredParams").size() == 2);
	auto cid = begin.body.at("ceremonyId").get<std::string>(), key = "recovery-ceremony:" + cid;
	auto pending = lapilli::json::parse(w.redis.get(key).value());
	LAPILLI_CHECK(pending.at("grantHash") == lapilli::crypto::sha256_hex(token) && pending.at("userId") == uid);
	auto sample = lapilli::json::parse(recovery_sample);
	pending["challenge"] = sample.at("challenge");
	w.redis.set_ex(key, pending.dump(), 300);
	p["ceremonyId"] = cid;
	p["response"] = sample.at("response");
	auto finish = post("/api/auth/passkey/recovery-finish", p.dump());
	LAPILLI_CHECK(finish.status == 200 && finish.body.at("recovered") == true && !w.redis.get(key));
	LAPILLI_CHECK(post("/api/auth/passkey/recovery-finish", p.dump()).status == 401);
	LAPILLI_CHECK(get("/api/auth/me", bearer).status == 401);
	LAPILLI_CHECK(
	    !w.db.query("SELECT 1 FROM users WHERE id=$1 AND auth_epoch=1 AND mfa_revision=1 AND recovery_generation=1",
	                {uid})
	         .empty());
	LAPILLI_CHECK(!w.db.query("SELECT 1 FROM passkeys WHERE id=$1 AND revoked_at IS NOT NULL", {old}).empty());
	LAPILLI_CHECK(
	    !w.db.query(
	             "SELECT 1 FROM security_events WHERE user_id=$1 AND kind='recovery.operator' AND severity='critical'",
	             {uid})
	         .empty());
}

LAPILLI_TEST("service: browser session code, current grant, binding, single-use operation, revocation") {
	auto &w = world();
	const auto user = app::random_uuid();
	w.db.query("INSERT INTO users(id,login,email,display_name,role,access_status) "
	           "VALUES($1,'svc','private@example.test','Service','general','active')",
	           {user});
	w.db.query(R"(INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition)
	VALUES('http-svc','http_svc','Service','http-client','unused',
	'{"hub_url":"https://hub.example.test","composite_origins":["https://svc.example.test"],
	"service_operations":[{"action":"delegate.dest.media.put","risk":"important","permissions":["service_operation.record.edit"]},{"action":"delegate.dest.record.view","risk":"read","permissions":["identity.basic"]},{"action":"record.view","risk":"read","permissions":["identity.basic"]},
	{"action":"record.edit","risk":"important","permissions":["service_operation.record.edit"]},
	{"action":"identity.organizations.read","risk":"sensitive_read","permissions":["service_operation.record.edit"]}]}'))");
	auto project = "Bearer " + w.project_token("http-client", "http-svc", 0);
	auto browser = current_token(user);
	auto issue = [&]() {
		return post("/api/auth/composite-session-code",
		            Json{{"target", "https://svc.example.test"},
		                 {"client_id", "http-client"},
		                 {"code_challenge", pkce_challenge(pkce_verifier)}}
		                .dump(),
		            browser);
	};
	w.db.query(R"(INSERT INTO user_service_consents(user_id,subject_kind,subject_key,declaration_version,granted,denied)
	VALUES($1,'project','http-svc',1,'["identity.basic","service_operation.record.edit"]','[]'))",
	           {user});
	auto exchange = [&]() {
		auto code = issue();
		LAPILLI_CHECK(code.status == 200);
		auto body = Json{{"code", code.body.at("authCode")}, {"code_verifier", pkce_verifier}}.dump();
		auto stale = "Bearer " + w.project_token("http-client", "http-svc", 2);
		LAPILLI_CHECK(post("/api/auth/exchange", body, stale).status == 401);
		auto result = post("/api/auth/exchange", body, project);
		LAPILLI_CHECK(result.status == 200 && result.body.at("user").at("email").is_null() &&
		              result.body.at("user").at("id") == user);
		LAPILLI_CHECK(post("/api/auth/exchange", body, project).status == 401);
		return Json{{"projectToken", result.body.at("projectToken")}, {"sessionBinding", std::string(43, 'b')}};
	};
	auto session = exchange();
	auto call = [&](const std::string &op, const Json &p) {
		return post("/api/auth/service/" + op, p.dump(), project);
	};
	LAPILLI_CHECK(call("check", session).status == 401);
	LAPILLI_CHECK(call("bind", session).status == 200 && call("bind", session).status == 200);
	auto wrong = session;
	wrong["sessionBinding"] = std::string(43, 'c');
	LAPILLI_CHECK(call("bind", wrong).status == 401);
	LAPILLI_CHECK(call("check", session).body.at("projectKey") == "http-svc");
	auto target = session;
	target["requestId"] = app::random_uuid();
	target["resource"] = "資料/1";
	target["contentDigest"] = std::string(43, 'd');
	target["action"] = "unknown";
	LAPILLI_CHECK(call("authorize", target).status == 403);
	target["action"] = "record.edit";
	auto permit = call("authorize", target);
	LAPILLI_CHECK(permit.status == 200 && permit.body.at("risk") == "important" && permit.body.at("expiresIn") == 30);
	LAPILLI_CHECK(call("authorize", target).status == 409);
	target["permit"] = permit.body.at("permit");
	LAPILLI_CHECK(call("consume", target).body.at("allowed") == true && call("consume", target).status == 403);
	target["requestId"] = app::random_uuid();
	target.erase("permit");
	target["permit"] = call("authorize", target).body.at("permit");
	target["resource"] = "資料/2";
	LAPILLI_CHECK(call("consume", target).status == 403);
	target.erase("permit");
	target["action"] = "identity.organizations.read";
	target["requestId"] = app::random_uuid();
	target["resource"] = "self:organizations";
	target["contentDigest"] = lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw("{}"));
	auto scoped = session;
	scoped["requestId"] = target.at("requestId");
	scoped["permit"] = call("authorize", target).body.at("permit");
	scoped["payload"] = Json{{"userId", user_b}}.dump();
	LAPILLI_CHECK(call("identity-organizations", scoped).status == 400);
	scoped["payload"] = "{}";
	LAPILLI_CHECK(call("identity-organizations", scoped).body.at("data").at("items").empty());
	LAPILLI_CHECK(call("identity-organizations", scoped).status == 403);
	w.db.query(
	    R"(INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition)
 VALUES('dest','dest','Destination','dest-client','unused','{"hub_url":"https://dest.example.test","service_operations":[{"action":"media.put","risk":"important","permissions":["service_operation.media.put"],"upload":{"maximumBytes":1024,"timeoutSeconds":60}},{"action":"record.view","risk":"read","permissions":["identity.basic"]}]}'))");
	auto destination = "Bearer " + w.project_token("dest-client", "dest", 0);
	Json op = {{"method", "GET"},
	           {"path", "/records/1?v=1"},
	           {"resource", "/records/1?v=1"},
	           {"contentDigest", std::string(43, 'd')},
	           {"headersDigest", std::string(43, 'e')},
	           {"action", "record.view"},
	           {"requestId", app::random_uuid()}};
	auto delegation = op;
	delegation.update(session);
	delegation["targetProject"] = "dest";
	delegation["targetAudience"] = "https://dest.example.test";
	LAPILLI_CHECK(call("delegate", delegation).status == 403);
	w.db.query(
	    R"(INSERT INTO user_service_consents(user_id,subject_kind,subject_key,declaration_version,granted,denied)
 VALUES($1,'project','dest',1,'["identity.basic","service_operation.media.put"]','[]'))",
	    {user});
	auto wrong_path = delegation;
	wrong_path["path"] = wrong_path["resource"] = "/x/../records";
	LAPILLI_CHECK(call("delegate", wrong_path).status == 400);
	auto issued = call("delegate", delegation);
	LAPILLI_CHECK(issued.status == 200 && call("delegate", delegation).status == 409);
	op["delegationToken"] = issued.body.at("delegationToken");
	auto consume = [&]() { return post("/api/auth/service/consume-delegation", op.dump(), destination); };
	LAPILLI_CHECK(call("consume-delegation", op).status == 403);
	op["method"] = "POST";
	LAPILLI_CHECK(consume().status == 403);
	op["method"] = "GET";
	auto accepted = consume();
	LAPILLI_CHECK(accepted.status == 200 && accepted.body.at("user").at("id") == user &&
	              accepted.body.at("sourceProject") == "http-svc");
	LAPILLI_CHECK(consume().status == 403);
	auto renew = [&]() {
		auto rid = app::random_uuid();
		op["requestId"] = rid;
		delegation["requestId"] = rid;
		op["delegationToken"] = call("delegate", delegation).body.at("delegationToken");
	};
	auto transfer = delegation;
	transfer["action"] = "media.put";
	transfer["method"] = "PUT";
	transfer["byteLength"] = 1025;
	transfer["requestId"] = app::random_uuid();
	LAPILLI_CHECK(call("delegate-upload", transfer).status == 403);
	transfer["byteLength"] = 16;
	auto target_call = [&](std::string route, const Json &q) {
		return post("/api/auth/service/" + route, q.dump(), destination);
	};
	auto reserve = [&]() {
		transfer["requestId"] = app::random_uuid();
		auto arrival = call("delegate-upload", transfer);
		LAPILLI_CHECK(arrival.status == 200 && call("delegate-upload", transfer).status == 409);
		auto q = transfer;
		for (auto key :
		     {"projectToken", "sessionBinding", "targetProject", "targetAudience", "byteLength", "contentDigest"})
			q.erase(key);
		q["arrivalToken"] = arrival.body.at("arrivalToken");
		q["requestBinding"] = std::string(43, 'z');
		q["risk"] = "important";
		q["limits"] = Json{{"maximumBytes", 32}, {"timeoutSeconds", 120}};
		auto b = target_call("begin-upload", q);
		LAPILLI_CHECK(b.status == 200 && b.body.at("limits").at("maximumBytes") == 32 &&
		              b.body.at("limits").at("timeoutSeconds") == 60);
		LAPILLI_CHECK(target_call("begin-upload", q).status == 403);
		q.erase("arrivalToken");
		q.erase("limits");
		q["receipt"] = b.body.at("receipt");
		q["byteLength"] = 16;
		q["contentDigest"] = transfer.at("contentDigest");
		return q;
	};
	auto finish = reserve();
	LAPILLI_CHECK(target_call("finalize-upload", finish).body.at("allowed") == true &&
	              target_call("finalize-upload", finish).status == 403);
	finish = reserve();
	auto different = finish;
	different["byteLength"] = 15;
	LAPILLI_CHECK(target_call("finalize-upload", different).status == 403 &&
	              target_call("finalize-upload", finish).status == 403);
	finish = reserve();
	different = finish;
	different["requestBinding"] = std::string(43, 'k');
	LAPILLI_CHECK(target_call("finalize-upload", different).status == 403 &&
	              target_call("finalize-upload", finish).status == 403);
	finish = reserve();
	Json cancel = {{"receipt", finish.at("receipt")}, {"requestBinding", finish.at("requestBinding")}};
	LAPILLI_CHECK(target_call("cancel-upload", cancel).status == 200 &&
	              target_call("finalize-upload", finish).status == 403);
	finish = reserve();
	renew();
	w.db.query("UPDATE user_service_consents SET decided_at=decided_at+interval "
	           "'1 second' WHERE user_id=$1 AND subject_key='dest'",
	           {user});
	LAPILLI_CHECK(consume().status == 403 && target_call("finalize-upload", finish).status == 403);
	renew();
	LAPILLI_CHECK(call("revoke", session).status == 200 && call("bind", session).status == 401);
	LAPILLI_CHECK(consume().status == 401);
	session = exchange();
	LAPILLI_CHECK(call("bind", session).status == 200);
	w.db.query("UPDATE user_service_consents SET "
	           "decided_at=decided_at+interval '1 second' WHERE user_id=$1",
	           {user});
	LAPILLI_CHECK(call("check", session).status == 401);
	session = exchange();
	LAPILLI_CHECK(call("bind", session).status == 200);
	w.db.query("UPDATE users SET auth_epoch=auth_epoch+1 WHERE id=$1", {user});
	LAPILLI_CHECK(call("check", session).status == 401);
	LAPILLI_CHECK(call("delegate", session).status == 400 && call("delegate-upload", session).status == 400);
}

LAPILLI_TEST("federation: two account proofs, one-time claim, revision, handoff and closure") {
	auto &w = world();
	auto a = app::random_uuid(), b = app::random_uuid();
	w.db.query("INSERT INTO users(id,login,display_name,role,access_status) "
	           "VALUES($1,'fa','A','general','active'),($2,'fb','B','general','active')",
	           {a, b});
	auto call = [&](const std::string &user, const std::string &action, const Json &p, std::string proof_action = "",
	                std::string resource = "") {
		auto bearer = current_token(user);
		std::string proof;
		if (!proof_action.empty())
			proof = app::issue_action_proof(w.redis, {user, app::http_action_binding(bearer.substr(7)),
			                                          "federation." + proof_action, resource})
			            .at("proof")
			            .get<std::string>();
		return request(http::verb::post, "/api/federation/" + action, p.dump(), bearer, "", proof);
	};
	auto created = call(b, "request-create", Json::object());
	LAPILLI_CHECK(created.status == 200);
	auto url = created.body.at("approveUrl").get<std::string>(), id = created.body.at("requestId").get<std::string>();
	Json token = {{"token", url.substr(url.find("#t=") + 3)}};
	auto claimed = call(a, "request-claim", token);
	LAPILLI_CHECK(claimed.status == 200 && claimed.body.at("joinerUserId").is_null() &&
	              claimed.body.at("approvalResource") == id && !claimed.body.contains("code"));
	LAPILLI_CHECK(call(a, "request-claim", token).body.at("code") == "federation_join_expired");
	auto code = created.body.at("code").get<std::string>();
	Json approval = {{"requestId", id}, {"code", code == "0000" ? "0001" : "0000"}};
	LAPILLI_CHECK(call(a, "request-approve", approval).status == 403);
	LAPILLI_CHECK(call(a, "request-approve", approval, "approve", id).body.at("code") ==
	              "federation_join_code_mismatch");
	approval["code"] = code;
	LAPILLI_CHECK(call(a, "request-approve", approval, "approve", id).body.at("state") == "approved");
	Json finish = {{"requestId", id}, {"deviceSecret", created.body.at("deviceSecret")}};
	LAPILLI_CHECK(call(b, "request-status", finish).body.at("state") == "approved");
	LAPILLI_CHECK(call(b, "join-complete", finish).status == 403);
	auto joined = call(b, "join-complete", finish, "join", id);
	LAPILLI_CHECK(joined.status == 200 && joined.body.at("members").size() == 2 && joined.body.at("revision") == 1);
	auto fid = joined.body.at("federationId").get<std::string>();
	LAPILLI_CHECK(call(b, "request-status", finish).body.at("state") == "completed");
	LAPILLI_CHECK(call(b, "join-complete", finish, "join", id).status == 409);
	Json update = {{"userId", b}, {"expectedRevision", 0}};
	LAPILLI_CHECK(call(a, "set-primary", update, "set_primary", fid).status == 409);
	update["expectedRevision"] = 1;
	LAPILLI_CHECK(call(b, "set-primary", update, "set_primary", fid).status == 403);
	LAPILLI_CHECK(call(a, "set-primary", update, "set_primary", fid).body.at("primaryUserId") == b);
	Json remove = {{"userId", a}, {"expectedRevision", 2}};
	LAPILLI_CHECK(call(b, "remove", remove, "remove", fid + ":" + a).body.at("federationId").is_null());
	LAPILLI_CHECK(call(a, "describe", Json::object()).body.at("members").empty());
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM account_federation_events WHERE federation_id=$1", {fid}).size() == 4);
}

LAPILLI_TEST("identity: consent, facility, reviewer, current tool scopes, revocations and minimal roster") {
	auto &w = world();
	auto uid = app::random_uuid(), facility = app::random_uuid(), reviewer = app::random_uuid();
	w.db.query("INSERT INTO users(id,login,display_name,role,access_status) VALUES($1,'roster-user','Aki "
	           "Mori','general','active'),($2,'reviewer','Reviewer','general','active')",
	           {uid, reviewer});
	w.db.query("INSERT INTO organizations(id,name,slug,created_by) VALUES($1,'School','school-live',$2)",
	           {facility, uid});
	const std::string root = "/api/identity/", base = root + "face-consent", q = "?facilityId=" + facility;
	auto self = current_token(uid);
	auto policy = get(base + "/policy");
	LAPILLI_CHECK(policy.status == 200 && policy.body.at("version") == "face-local-v1" &&
	              policy.body.at("policies").size() == 3);
	Json input = {{"policyVersion", "face-photo-v1"}, {"facilityId", facility}};
	LAPILLI_CHECK(post(base, input.dump(), self).status == 409);
	input["policyVersion"] = "face-local-v1";
	LAPILLI_CHECK(post(base, input.dump(), self).status == 403);
	w.db.query(
	    "INSERT INTO organization_members(organization_id,user_id,role) VALUES($1,$2,'member'),($1,$3,'maintainer')",
	    {facility, uid, reviewer});
	auto created = post(base, input.dump(), self);
	LAPILLI_CHECK(created.status == 201 &&
	              created.body.at("consentId") == post(base, input.dump(), self).body.at("consentId"));
	LAPILLI_CHECK(get(base + "/status", self).body.at("items").size() == 1);
	LAPILLI_CHECK(get(base + "s" + q, self).status == 403);
	auto tool = app::random_uuid();
	w.db.query(
	    R"(INSERT INTO tool_clients(id,name,client_id,client_secret_hash,owner_user_id,scopes) VALUES($1,'Reader','face-reader','unused',$2,'["face-consent:read","face-consent:revoke","face-revocation:read"]'))",
	    {tool, reviewer});
	auto token = "Bearer " +
	             core::jwt::sign_hs256(
	                 Json{{"sub", tool},
	                      {"owner", reviewer},
	                      {"scopes", Json::array({"face-consent:read", "face-consent:revoke", "face-revocation:read"})},
	                      {"tokenType", "tool"}},
	                 w.config.jwt_secret, core::now_ms() / 1000, 900);
	LAPILLI_CHECK(get(base + "s" + q, token).body.at("consents").size() == 1);
	LAPILLI_CHECK(get(base + "/status", token).status == 401);
	Json withdrawal = {{"facilityId", facility}, {"userId", uid}, {"revokedBy", uid}};
	LAPILLI_CHECK(post(base + "/revoke", withdrawal.dump(), token).status == 403);
	withdrawal["revokedBy"] = reviewer;
	LAPILLI_CHECK(post(base + "/revoke", withdrawal.dump(), token).body.at("revoked") == 1);
	LAPILLI_CHECK(get(base + "/status", self).body.at("items").empty());
	LAPILLI_CHECK(get(root + "face-revocations" + q, token).body.at("revocations").at(0).at("reason") == "withdrawn");
	LAPILLI_CHECK(post(base, input.dump(), self).status == 201);
	w.db.query("UPDATE face_consents SET at=now()-interval '366 days' WHERE user_id=$1 AND revoked_at IS NULL", {uid});
	LAPILLI_CHECK(get(base + "/status", self).body.at("items").empty());
	LAPILLI_CHECK(get(root + "face-revocations" + q, token).body.at("revocations").size() == 2);
	LAPILLI_CHECK(request(http::verb::delete_, base + q, "", self).body.at("revoked") == 0);
	w.db.query("UPDATE tool_clients SET scopes='[]' WHERE id=$1", {tool});
	LAPILLI_CHECK(get(base + "s" + q, token).status == 403);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM operation_logs WHERE session_id='identity:face' AND "
	                         "params->>'delegatedUserId'=$1 AND params->>'actorServiceId'=$2",
	                         {reviewer, tool})
	                  .size() == 1);
	w.db.query(
	    R"(INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition) VALUES('roster','roster','Roster','roster-client','unused','{"service_scopes":["identity-roster:read"]}'))");
	auto project = "Bearer " + w.project_token("roster-client", "roster", 0);
	LAPILLI_CHECK(get(base + "s" + q, project).status == 403);
	LAPILLI_CHECK(get(root + "face-revocations" + q, project).status == 403);
	LAPILLI_CHECK(post(base + "/revoke", withdrawal.dump(), project).status == 403);
	auto roster = get(root + "roster" + q, project);
	LAPILLI_CHECK(roster.status == 200 && roster.body.at("users").size() == 2);
	LAPILLI_CHECK(roster.body.dump().find("A.M. / ") != std::string::npos &&
	              roster.body.dump().find("Aki Mori") == std::string::npos);
	w.db.query("UPDATE managed_projects SET credential_generation=1 WHERE key='roster'");
	LAPILLI_CHECK(get(root + "roster" + q, project).status == 401);
}

LAPILLI_TEST("顔の同意と失効: service_scopes に宣言したサービスは、自分の資格で読み取りと撤回ができる") {
	auto &w = world();
	const auto student = app::random_uuid(), reviewer = app::random_uuid(), facility = app::random_uuid();
	w.db.query("INSERT INTO users(id,login,display_name,role,access_status) VALUES($1,'sync-student','S','general','active'),"
	           "($2,'sync-reviewer','R','general','active')",
	           {student, reviewer});
	w.db.query("INSERT INTO organizations(id,name,slug,created_by) VALUES($1,'Sync','consent-sync',$2)", {facility, reviewer});
	w.db.query("INSERT INTO organization_members(organization_id,user_id,role) VALUES($1,$2,'member'),($1,$3,'maintainer')",
	           {facility, student, reviewer});
	const auto declare = [&](const std::string &key, const std::string &scopes) {
		w.db.query("INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition) "
		           "VALUES($1::text,$1::text,$1::text,$2,'unused',jsonb_build_object('service_scopes',$3::jsonb))",
		           {key, key + "-client", scopes});
		return "Bearer " + w.project_token(key + "-client", key, 0);
	};
	const auto gate = declare("consentgate", R"(["face-consent:read","face-consent:revoke","face-revocation:read"])");
	const auto reader = declare("consentreader", R"(["face-consent:read"])");
	const std::string consents = "/api/identity/face-consents?facilityId=" + facility;
	const std::string revocations = "/api/identity/face-revocations?facilityId=" + facility;
	const std::string revoke = "/api/identity/face-consent/revoke";
	const Json policy = get("/api/identity/face-consent/policy").body;
	const Json input = {{"facilityId", facility}, {"policyVersion", policy.at("version")}};
	LAPILLI_CHECK_EQ(post("/api/identity/face-consent", input.dump(), "Bearer " + w.token_for(student)).status, 201);

	LAPILLI_CHECK(get(consents, gate).body.at("consents").at(0).at("revokedAt").is_null());
	LAPILLI_CHECK_EQ(get(consents, reader).status, 200);
	LAPILLI_CHECK_EQ(get(revocations, reader).status, 403);
	Json withdrawal = {{"facilityId", facility}, {"userId", student}, {"revokedBy", student}};
	LAPILLI_CHECK_EQ(post(revoke, withdrawal.dump(), gate).status, 403); // 立ち会いは、その施設の職員だけ
	withdrawal["revokedBy"] = reviewer;
	LAPILLI_CHECK_EQ(post(revoke, withdrawal.dump(), reader).status, 403);
	LAPILLI_CHECK(post(revoke, withdrawal.dump(), gate).body.at("revoked") == 1);
	LAPILLI_CHECK(get(consents, gate).body.at("consents").at(0).at("revokedAt").is_string());
	LAPILLI_CHECK_EQ(get(revocations, gate).body.at("revocations").size(), std::size_t{1});

	// 撤回は、対象の人の台帳に、サービスと立ち会った職員を分けて残す。
	LAPILLI_CHECK_EQ(w.db.query("SELECT 1 FROM operation_logs WHERE user_id=$1 AND method='identity.face_consent.revoke' AND "
	                            "params->'actor'->>'kind'='service' AND params->>'actorServiceId'='consentgate-client' AND "
	                            "params->>'delegatedUserId'=$2",
	                            {student, reviewer})
	                     .size(),
	                 std::size_t{1});
	// 宣言を外すと、次の要求から通らない。
	w.db.query("UPDATE managed_projects SET schema_definition='{}' WHERE key='consentgate'");
	LAPILLI_CHECK_EQ(get(consents, gate).status, 403);
}

LAPILLI_TEST("passkey/export: 指定した施設の所属者の、失効していない公開鍵だけを渡す") {
	auto &w = world();
	const auto member = app::random_uuid(), outsider = app::random_uuid(), here = app::random_uuid(), there = app::random_uuid();
	w.db.query("INSERT INTO users(id,login,display_name,role,access_status) VALUES($1,'export-member','Member','general','active'),"
	           "($2,'export-outsider','Outsider','admin','active')",
	           {member, outsider});
	w.db.query("INSERT INTO organizations(id,name,slug,created_by) VALUES($1,'Here','export-here',$3),($2,'There','export-there',$3)",
	           {here, there, outsider});
	w.db.query("INSERT INTO organization_members(organization_id,user_id,role) VALUES($1,$3,'member'),($2,$3,'maintainer'),($2,$4,'owner')",
	           {here, there, member, outsider});
	// 77 バイトの鍵。base64 が 76 字を超えても改行を挟まない。
	w.db.query("INSERT INTO passkeys(id,user_id,credential_id,public_key,counter,transports,revoked_at) VALUES"
	           "(gen_random_uuid(),$1,'export-live',decode(repeat('a5',77),'hex'),7,'[\"internal\",\"hybrid\"]',NULL),"
	           "(gen_random_uuid(),$1,'export-revoked','\\x01',0,'[]',now()),"
	           "(gen_random_uuid(),$2,'export-outsider','\\x02',0,'[]',NULL)",
	           {member, outsider});
	w.db.query("INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition) VALUES"
	           "('gate','gate','Gate','gate-client','unused','{\"service_scopes\":[\"passkey:export\"]}'),"
	           "('nogate','nogate','No gate','nogate-client','unused','{\"service_scopes\":[\"identity-roster:read\"]}')");
	const std::string path = "/api/auth/passkey/export", project = "Bearer " + w.project_token("gate-client", "gate", 0);

	const auto reply = get(path + "?facilityId=" + here, project);
	LAPILLI_CHECK_EQ(reply.status, 200);
	const Json expected = {{"facilityId", here},
	                       {"credentials", Json::array({Json{{"userId", member},
	                                                       {"credentialId", "export-live"},
	                                                       {"publicKey", lapilli::crypto::base64_encode(std::string(77, '\xa5'))},
	                                                       {"counter", 7},
	                                                       {"transports", Json::array({"internal", "hybrid"})},
	                                                       {"roles", Json::array({"member"})},       // ほかの施設での役割と
	                                                       {"facilityIds", Json::array({here})}}})}}; // 所属は出さない
	LAPILLI_CHECK(reply.body == expected);
	LAPILLI_CHECK_EQ(get(path + "?facilityId=" + there, current_token(outsider)).body.at("credentials").size(), 2U); // 管理者
	LAPILLI_CHECK_EQ(get(path + "?facilityId=" + app::random_uuid(), project).status, 404);
	w.db.query("DELETE FROM organization_members WHERE organization_id=$1", {here}); // 所属が外れたら、次の回から入らない
	LAPILLI_CHECK(get(path + "?facilityId=" + here, project).body == (Json{{"facilityId", here}, {"credentials", Json::array()}}));

	// 施設を言わない要求には、全員分を返さずに断る。
	for (const std::string query : {"", "?facilityId=", "?facilityId=all", "?project=gate"}) LAPILLI_CHECK_EQ(get(path + query, project).status, 400);
	LAPILLI_CHECK_EQ(get(path + "?facilityId=" + here, "Bearer " + w.project_token("nogate-client", "nogate", 0)).status, 403);
	LAPILLI_CHECK_EQ(get(path + "?facilityId=" + here, current_token(member)).status, 403);
	LAPILLI_CHECK_EQ(get(path + "?facilityId=" + here).status, 401);
	LAPILLI_CHECK_EQ(post(path + "?facilityId=" + here, "{}", project).status, 501); // GET だけ
	w.db.query("UPDATE managed_projects SET is_active=false WHERE key='gate'");
	LAPILLI_CHECK_EQ(get(path + "?facilityId=" + here, project).status, 401);
}

LAPILLI_TEST("onsite: admin registry, Node SPKI and URL normalization, "
             "permanent revocation") {
	auto &w = world();
	auto uid = app::random_uuid(), admin = app::random_uuid();
	w.db.query("INSERT INTO users(id,login,display_name,role,access_status) "
	           "VALUES($1,'localstaff','Staff','general','active'),($2,'"
	           "localadmin','Admin','admin','active')",
	           {uid, admin});
	auto token = current_token(admin);
	std::string root = "/api/admin/onsite-kiosks";
	auto expected = lapilli::json::parse(kiosk_sample);
	auto p = expected;
	auto id = "lan:" + app::random_uuid();
	p["lanId"] = id;
	p["placeId"] = "site1";
	p["label"] = " 入口 ";
	p["lanUrl"] = "https://LAN.example.test:443/check///";
	LAPILLI_CHECK(get(root).status == 401 && get(root, current_token(uid)).status == 403);
	LAPILLI_CHECK(post(root, p.dump(), "Bearer " + w.project_token("http-client", "http-svc", 0)).status == 401);
	auto bad = p;
	bad["publicKeyPem"] = "invalid";
	LAPILLI_CHECK(post(root, bad.dump(), token).status == 400);
	bad = p;
	bad["lanUrl"] = "https://lan.example.test/check?x";
	LAPILLI_CHECK(post(root, bad.dump(), token).status == 400);
	auto registered = post(root, p.dump(), token);
	LAPILLI_CHECK(registered.status == 200);
	auto kiosk = registered.body.at("kiosk");
	LAPILLI_CHECK(kiosk.at("publicKeyPem") == expected.at("publicKeyPem") &&
	              kiosk.at("lanUrl") == expected.at("lanUrl") && kiosk.at("label") == "入口");
	p.erase("label");
	LAPILLI_CHECK(post(root, p.dump(), token).body.at("kiosk").at("label").is_null());
	LAPILLI_CHECK(get(root, token).body.at("kiosks").dump().find(id) != std::string::npos);
	auto path = root + "/lan%3A" + id.substr(4) + "/revoke";
	LAPILLI_CHECK(post(path, "{}", current_token(uid)).status == 403);
	auto revoked = post(path, "{}", token).body.at("kiosk");
	LAPILLI_CHECK(revoked.at("status") == "revoked" && !revoked.at("revokedAt").is_null());
	LAPILLI_CHECK(post(path, "{}", token).body.at("kiosk").at("revokedAt") == revoked.at("revokedAt"));
	LAPILLI_CHECK(post(root, p.dump(), token).status == 409);
	w.db.query("UPDATE users SET access_status='pending' WHERE id=$1", {admin});
	LAPILLI_CHECK(get(root, token).status == 403);
	w.db.query("UPDATE users SET role='general',access_status='active' WHERE id=$1", {admin});
	LAPILLI_CHECK(get(root, token).status == 401 && get(root, current_token(admin)).status == 403);
	LAPILLI_CHECK(post("/api/mfa/onsite/attestations", "{}", token).status == 401);
}

LAPILLI_TEST("recovery: inspect and cancel a pending request with an existing "
             "key proof") {
	auto &w = world();
	auto user = app::random_uuid(), candidate = app::random_uuid(), id = app::random_uuid();
	w.db.query("INSERT INTO users(id,login,display_name,role,access_status) "
	           "VALUES($1,'pendingrecovery','Pending','general','active')",
	           {user});
	auto bearer = current_token(user);
	std::string root = "/api/auth/passkey/recovery-";
	auto status = [&]() { return post(root + "code-status", "{}", bearer).body; };
	LAPILLI_CHECK(status().at("canIssueWithoutProof") == true);
	w.db.query("INSERT INTO "
	           "passkey_candidates(id,user_id,purpose,credential_id,public_key,nickname)"
	           " VALUES($1,$2,'recovery','candidate-recovery','unused','phone')",
	           {candidate, user});
	w.db.query("INSERT INTO "
	           "user_recovery_codes(id,user_id,secret_digest,key_id,generation) "
	           "VALUES($1,$2,'unused','test',0)",
	           {id, user});
	w.db.query("INSERT INTO "
	           "recovery_requests(id,user_id,recovery_code_id,candidate_id,auth_"
	           "epoch,recovery_generation,eligible_at) "
	           "VALUES($1,$2,$3,$4,0,0,now()+interval '24 hours')",
	           {id, user, id, candidate});
	auto info = status();
	LAPILLI_CHECK(info.at("hasActiveCode") == true && info.at("canIssueWithoutProof") == false &&
	              info.at("pendingRecovery").at("device") == "phone");
	auto cancel = [&](const std::string &proof) {
		return request(http::verb::post, root + "request-cancel", Json{{"requestId", id}}.dump(), bearer, "", proof);
	};
	auto issue = [&]() {
		return app::issue_action_proof(
		           w.redis, {user, app::http_action_binding(bearer.substr(7)), "recovery_request.cancel", id})
		    .at("proof")
		    .get<std::string>();
	};
	LAPILLI_CHECK(cancel("").status == 403);
	auto proof = issue();
	LAPILLI_CHECK(cancel(proof).status == 200 && cancel(proof).status == 403 && cancel(issue()).status == 409);
	LAPILLI_CHECK(status().at("pendingRecovery").is_null() && status().at("hasActiveCode") == false);
	LAPILLI_CHECK(!w.db.query("SELECT 1 FROM passkey_candidates c JOIN security_events e "
	                          "ON c.user_id=e.user_id WHERE c.id=$1 AND c.revoked_at IS "
	                          "NOT NULL AND e.kind='recovery.cancelled'",
	                          {candidate})
	                   .empty());
	LAPILLI_CHECK(post(root + "code-issue", "{}", bearer).status == 201);
}

LAPILLI_TEST("venue: scoped Ed25519 LAN statement, purpose, binding, one-use challenge, status privacy") {
	auto &w = world();
	auto user = app::random_uuid(), place = app::random_uuid(), lan = app::random_uuid();
	w.db.query(
	    "INSERT INTO users(id,login,display_name,role,access_status) VALUES($1,'venueadmin','Venue','admin','active')",
	    {user});
	w.db.query("INSERT INTO organizations(id,name,slug,created_by) VALUES($1,'Site','venue-site',$2)", {place, user});
	w.db.query(R"(INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition)
 VALUES('venue','venue','Venue','venue-client','unused','{"service_scopes":["venue-registration:submit","onsite-mfa:submit"]}'))");
	auto admin = current_token(user), project = "Bearer " + w.project_token("venue-client", "venue", 0);
	std::string root = "/api/auth/venue-registration/";
	auto start = [&]() { return post(root + "start", "{}"); };
	LAPILLI_CHECK(start().status == 503);
	auto seed = lapilli::crypto::random_bytes(32);
	auto pub = core::paseto::ed25519_public_from_seed(seed);
	std::string der = "\x30\x2a\x30\x05\x06\x03\x2b\x65\x70\x03\x21";
	der.push_back(0);
	der += pub;
	auto pem = "-----BEGIN PUBLIC KEY-----\n" + lapilli::crypto::base64_encode(der) + "\n-----END PUBLIC KEY-----\n";
	Json kiosk = {{"lanId", lan}, {"placeId", place}, {"publicKeyPem", pem}, {"lanUrl", "https://venue.test"}};
	LAPILLI_CHECK(post("/api/admin/onsite-kiosks", kiosk.dump(), admin).status == 200);
	auto challenge = start().body;
	LAPILLI_CHECK(challenge.at("kiosks").size() == 1 && !challenge.at("kiosks").at(0).contains("publicKeyPem"));
	auto id = challenge.at("challengeId").get<std::string>();
	auto status = [&]() { return get(root + "status?challengeId=" + id).body; };
	LAPILLI_CHECK(status().at("state") == "pending");
	auto nonce = challenge.at("nonce").get<std::string>();
	LAPILLI_CHECK(!w.db.query("SELECT 1 FROM venue_registration_challenges WHERE id=$1 AND nonce_hash=$2 AND "
	                          "expires_at-created_at=interval '5 minutes'",
	                          {id, lapilli::crypto::sha256_hex(nonce)})
	                   .empty());
	Json p = {{"lanId", lan},    {"placeId", place},           {"sub", nullptr},
	          {"nonce", nonce},  {"issuedAt", core::now_ms()}, {"purpose", "registration"},
	          {"method", "lan"}, {"assurance", "network"}};
	auto sign = [&]() {
		auto body = lapilli::crypto::base64url_encode(p.dump());
		std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
		    EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr,
		                                 core::openssl_bytes(std::string_view(seed)), seed.size()),
		    EVP_PKEY_free);
		std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
		std::string signature(64, '\0');
		auto len = signature.size();
		LAPILLI_CHECK(key && ctx && EVP_DigestSignInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) == 1);
		LAPILLI_CHECK(EVP_DigestSign(ctx.get(), core::openssl_bytes(signature), &len,
		                             core::openssl_bytes(std::string_view(body)), body.size()) == 1);
		return Json{{"attestation", body + "." + lapilli::crypto::base64url_encode(signature)}}.dump();
	};
	auto submit = [&]() { return post(root + "attestations", sign(), project); };
	LAPILLI_CHECK(post(root + "attestations", sign()).status == 401);
	LAPILLI_CHECK(
	    post(root + "attestations", sign(), "Bearer " + w.project_token("http-client", "http-svc", 0)).status == 403);
	auto original = seed;
	seed = lapilli::crypto::random_bytes(32);
	LAPILLI_CHECK(submit().body.at("error") == "invalid_signature");
	seed = original;
	p["purpose"] = "mfa";
	LAPILLI_CHECK(submit().body.at("error") == "purpose_mismatch");
	p["purpose"] = "registration";
	p["sub"] = user;
	LAPILLI_CHECK(submit().body.at("error") == "subject_mismatch");
	p["sub"] = nullptr;
	p["issuedAt"] = core::now_ms() - 121000;
	LAPILLI_CHECK(submit().body.at("error") == "stale");
	p["issuedAt"] = core::now_ms();
	p["placeId"] = app::random_uuid();
	LAPILLI_CHECK(submit().body.at("error") == "place_not_allowed");
	p["placeId"] = place;
	LAPILLI_CHECK(submit().body.at("accepted") == true && submit().status == 409);
	LAPILLI_CHECK(status().size() == 1 && status().at("state") == "verified");
	// Bind the public Node fixtures to real signup records by replacing only the random challenge.
	auto samples = lapilli::json::parse(venue_signup_samples);
	std::string signup = "/api/auth/passkey/signup-";
	auto enroll = [&](int index) {
		auto b = post(signup + "begin", "{}");
		LAPILLI_CHECK(b.status == 200);
		auto sid = b.body.at("signupId").get<std::string>();
		auto key = "passkey:signup:" + sid;
		auto record = lapilli::json::parse(w.redis.get(key).value());
		auto uid = record.at("userId").get<std::string>();
		LAPILLI_CHECK(record.size() == 2 && record.at("challenge") == b.body.at("options").at("challenge"));
		LAPILLI_CHECK(b.body.at("options").at("user").at("name") == "Cernere " + uid.substr(0, 8));
		LAPILLI_CHECK(w.db.query("SELECT id FROM users WHERE id=$1", {uid}).empty());
		record["challenge"] = samples.at(index).at("challenge");
		w.redis.set_ex(key, record.dump(), 300);
		return Json{{"signupId", sid}, {"response", samples.at(index).at("response")}};
	};
	auto finish = [&](const Json &body) { return post(signup + "finish", body.dump()); };
	auto account = enroll(0);
	account["venueChallengeId"] = app::random_uuid();
	LAPILLI_CHECK(finish(account).status == 422);
	account["venueChallengeId"] = id;
	auto created = finish(account);
	LAPILLI_CHECK(created.status == 201 && created.body.at("user").at("registrationOrigin") == "venue");
	auto uid = created.body.at("user").at("id").get<std::string>();
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM users u JOIN organization_members m ON u.id=m.user_id "
	                         "JOIN access_decisions a ON u.id=a.target_user_id JOIN passkeys k ON k.user_id=u.id "
	                         "JOIN refresh_sessions r ON r.user_id=u.id WHERE u.id=$1 AND u.access_status='active' "
	                         "AND u.access_revision=1 AND u.role='general' AND m.role='member' AND m.organization_id=$2 "
	                         "AND a.reason_code='venue_registration' AND a.actor_user_id IS NULL", {uid, place}).size()==1);
	LAPILLI_CHECK(finish(account).status == 422);
	account.erase("venueChallengeId");
	LAPILLI_CHECK(finish(account).status == 400);
	auto other = enroll(1);
	other["venueChallengeId"] = id;
	LAPILLI_CHECK(finish(other).status == 422);
	other.erase("venueChallengeId");
	auto pending = finish(other);
	LAPILLI_CHECK(pending.status == 201 && pending.body.at("user").at("registrationOrigin") == "outside_venue");
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM users u WHERE id=$1 AND access_status='pending' AND role='general' "
	                         "AND NOT EXISTS(SELECT 1 FROM organization_members WHERE user_id=u.id)",
	                         {pending.body.at("user").at("id").get<std::string>()}).size()==1);
	LAPILLI_CHECK(status().at("state") == "expired");
	auto mu = app::load_mfa_user(w.db, user);
	auto record = Json{{"userId", user},
	                   {"snapshot", app::mfa_snapshot(mu)},
	                   {"purpose", "manage"},
	                   {"binding", app::http_action_binding(admin.substr(7))},
	                   {"projectKey", nullptr},
	                   {"mfaRevision", mu.mfa_revision},
	                   {"onsite", Json{{"allowedPlaceIds", Json::array({place})}, {"minAssurance", "medium"}}}};
	auto ticket = app::issue_mfa_ticket(w.redis, record);
	auto begin = [&]() { return mfa("onsite/start", Json{{"mfaToken", ticket}}).body; };
	auto verify = [&]() { return mfa("manage/verify", Json{{"mfaToken", ticket}, {"method", "onsite"}}, admin); };
	auto prove = [&]() { return post("/api/mfa/onsite/attestations", sign(), project); };
	p["nonce"] = begin().at("nonce");
	p["purpose"] = "mfa";
	p["sub"] = user;
	auto active = begin();
	LAPILLI_CHECK(active.at("kiosks").size() == 1 && verify().status == 409);
	LAPILLI_CHECK(prove().body.at("error") == "nonce_unknown");
	p["nonce"] = active.at("nonce");
	LAPILLI_CHECK(prove().body.at("error") == "assurance_insufficient");
	p["method"] = "passkey";
	p["assurance"] = "medium";
	p["sub"] = app::random_uuid();
	LAPILLI_CHECK(prove().body.at("error") == "subject_mismatch");
	p["sub"] = user;
	p["assurance"] = "high";
	LAPILLI_CHECK(prove().body.at("error") == "assurance_insufficient");
	p["assurance"] = "medium";
	LAPILLI_CHECK(prove().status == 200 && prove().status == 409);
	LAPILLI_CHECK(verify().status == 200 && verify().status == 401);
 w.db.query(R"(UPDATE managed_projects SET schema_definition=schema_definition || '{"hub_url":"https://venue.test","onsite_mfa":{"required":true,"min_assurance":"medium"}}'::jsonb WHERE key='venue')");
	w.db.query(R"(INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition)
	    VALUES('glab','glab','School','test-glab','unused',
	    '{"hub_url":"https://school.example.test","composite_origins":["https://school.example.test"],
	      "onsite_mfa":{"required":true,"min_assurance":"medium"}}'))");
	w.db.query(R"(INSERT INTO user_service_consents(user_id,subject_kind,subject_key,declaration_version,granted,denied)
	    VALUES($1,'project','glab',1,'["identity.basic"]','[]'))", {user});
	Json input{{"target","https://school.example.test"}, {"targetMode","post_message"}, {"client_id","test-glab"},
	           {"state",std::string(32,'s')}, {"code_challenge",pkce_challenge(pkce_verifier)}};
	auto onsite = [&](const std::string &action, const Json &body) {
		return request(http::verb::post,"/api/auth/composite-onsite/"+action,body.dump(),admin,"http://localhost:5173");
	};
	LAPILLI_CHECK(post("/api/auth/composite-onsite/begin",input.dump(),admin).status==403);
	LAPILLI_CHECK(onsite("available",input).body.at("available")==true);
	auto step = onsite("begin",input);
	LAPILLI_CHECK(step.status==200);
	p["nonce"]=step.body.at("nonce");
	input["mfaToken"]=step.body.at("mfaToken");
	LAPILLI_CHECK(onsite("finish",input).body.at("pending")==true);
	auto changed=input;
	changed["state"]=std::string(32,'t');
	LAPILLI_CHECK(onsite("finish",changed).status==401);
	changed=input;
	changed["code_challenge"]=pkce_challenge(std::string(43,'z'));
	LAPILLI_CHECK(onsite("finish",changed).status==401);
	p["issuedAt"]=core::now_ms();
	LAPILLI_CHECK(prove().status==200);
	auto code=onsite("finish",input);
	LAPILLI_CHECK(code.status==200 && code.body.contains("authCode"));
	LAPILLI_CHECK(onsite("finish",input).status==401);
	auto client="Bearer "+w.project_token("test-glab","glab",0);
	auto exchange_body=Json{{"code",code.body.at("authCode")},{"code_verifier",pkce_verifier}}.dump();
	auto result=post("/api/auth/exchange",exchange_body,client);
	LAPILLI_CHECK(result.status==200 && result.body.at("user").at("id")==user);
	LAPILLI_CHECK(post("/api/auth/exchange",exchange_body,client).status==401);
	auto session=Json{{"projectToken",result.body.at("projectToken")},{"sessionBinding",std::string(43,'b')}}.dump();
	LAPILLI_CHECK(post("/api/auth/service/bind",session,client).status==200);
	LAPILLI_CHECK(post("/api/auth/service/check",session,client).status==200);
	w.db.query("UPDATE managed_projects SET schema_definition=jsonb_set(schema_definition,"
	           "'{onsite_mfa,min_assurance}','\"high\"') WHERE key='glab'");
	LAPILLI_CHECK(post("/api/auth/service/check",session,client).status==401);
 Json request_token = {{"project_key", "venue"}, {"hub_url", "https://venue.test"}};
 auto issue_project = [&]() { return post("/api/auth/project-token", request_token.dump(), admin); };
 auto required = issue_project();
 LAPILLI_CHECK(required.status == 403 && required.body.at("error") == "onsite_mfa_required" &&
	           !required.body.contains("accessToken"));
 ticket = required.body.at("mfaToken").get<std::string>();
 request_token["mfaToken"] = ticket;
 LAPILLI_CHECK(verify().status == 401 && issue_project().status == 409);
 request_token["hub_url"] = "https://elsewhere.test";
 LAPILLI_CHECK(issue_project().status == 403);
 request_token["hub_url"] = "https://venue.test";
 p["nonce"] = begin().at("nonce");
 LAPILLI_CHECK(prove().status == 200);
 w.db.query(
	 R"(UPDATE managed_projects SET schema_definition=jsonb_set(schema_definition,'{onsite_mfa,min_assurance}','"high"') WHERE key='venue')");
 LAPILLI_CHECK(issue_project().status == 403);
 request_token.erase("mfaToken");
 ticket = issue_project().body.at("mfaToken").get<std::string>();
 request_token["mfaToken"] = ticket;
 p["nonce"] = begin().at("nonce");
 LAPILLI_CHECK(prove().status == 403);
 p["method"] = "face";
 p["assurance"] = "high";
 LAPILLI_CHECK(prove().status == 200);
 auto signed_token = issue_project();
 LAPILLI_CHECK(signed_token.status == 200 && signed_token.body.at("audience") == "https://venue.test" &&
	           issue_project().status == 401);
 p["method"] = "passkey";
 p["assurance"] = "medium";
 ticket = app::issue_mfa_ticket(w.redis, record);
 p["nonce"] = begin().at("nonce");
 LAPILLI_CHECK(prove().status == 200);
 LAPILLI_CHECK(post("/api/admin/onsite-kiosks/" + lan + "/revoke", "{}", admin).status == 200);
 LAPILLI_CHECK(verify().status == 401);
 w.db.query("UPDATE managed_projects SET credential_generation=1 WHERE key='venue'");
 w.db.query("UPDATE venue_registration_challenges SET expires_at=now()-interval '25 hours' WHERE id=$1", {id});
 app::purge_venue_challenges(w.db);
 LAPILLI_CHECK(w.db.query("SELECT id FROM venue_registration_challenges WHERE id=$1", {id}).empty());
 LAPILLI_CHECK(submit().status == 401);
}

LAPILLI_TEST("schema-export: scoped metadata only, active list and explicit inactive key") {
	auto &w = world();
	auto admin = app::random_uuid(), uid = app::random_uuid();
	w.db.query("INSERT INTO users(id,login,display_name,role,access_status) VALUES"
	           "($1,'expadmin','Owner','admin','active'),($2,'expuser','Reader','general','active')", {admin, uid});
	w.db.query(R"(INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition,is_active)
	              VALUES('exptest','exptest','Export','exptest-client','unused','{}',true),
	                    ('oldexport','oldexport','Archived','oldexport-client','unused','{"modules":[]}',false))");
	std::string path = "/api/admin/projects/schema-export";
	auto project = "Bearer " + w.project_token("exptest-client", "exptest", 0);
	LAPILLI_CHECK(get(path).status == 401 && get(path, current_token(uid)).status == 403);
	LAPILLI_CHECK(get(path, project).status == 403);
	w.db.query(R"(UPDATE managed_projects SET schema_definition='{"service_scopes":["project-schema:read"]}' WHERE key='exptest')");
	auto all = get(path, project);
	LAPILLI_CHECK(all.status == 200 && all.body.dump().find("oldexport") == std::string::npos);
	bool found = false;
	for (auto &entry : all.body.at("projects")) {
		if (entry.at("key") == "exptest") found = true;
		LAPILLI_CHECK(entry.size() == 4 && entry.contains("schemaDefinition") && entry.contains("name") && entry.contains("description"));
	}
	LAPILLI_CHECK(found);
	auto detail = get(path + "?key=old%65xport", current_token(admin));
	auto expected = lapilli::json::parse(R"({"projects":[{"key":"oldexport","name":"Archived","description":"","schemaDefinition":{"modules":[]}}]})");
	LAPILLI_CHECK(detail.status == 200 && detail.body == expected);
	LAPILLI_CHECK(get(path + "?key=absent-project", project).status == 404);
	w.db.query("UPDATE managed_projects SET credential_generation=1 WHERE key='exptest'");
	LAPILLI_CHECK(get(path, project).status == 401);
}

LAPILLI_TEST("会場の確認が済んだ人の登録は、同じ接続元からでも確認 1 件ごとに数える") {
	auto &w = world();
	const auto user = app::random_uuid(), place = app::random_uuid(), lan = app::random_uuid();
	w.db.query("INSERT INTO users(id,login,display_name,role,access_status) VALUES($1,'crowdadmin','Crowd','admin','active')", {user});
	w.db.query("INSERT INTO organizations(id,name,slug,created_by) VALUES($1,'Crowd','crowd-site',$2)", {place, user});
	w.db.query("INSERT INTO onsite_kiosks(lan_id,place_id,public_key_pem,lan_url,status) VALUES($1,$2,'unused','https://crowd.test','active')",
	           {lan, place});
	const auto begin = [&](const Json &p) {
		return request(http::verb::post, "/api/auth/passkey/signup-begin", p.dump(), "", "", "", "", "", "192.0.2.77").status;
	};
	const auto challenge = [&](const char *verified) {
		const auto id = app::random_uuid();
		w.db.query("INSERT INTO venue_registration_challenges(id,nonce_hash,expires_at,verified_at,lan_id,place_id) "
		           "VALUES($1,$2,now()+interval '5 minutes',CASE WHEN $3='yes' THEN clock_timestamp() END,$4,$5)",
		           {id, lapilli::crypto::sha256_hex(id), std::string(verified), lan, place});
		return Json{{"venueChallengeId", id}};
	};
	for (int i = 0; i < 5; ++i) LAPILLI_CHECK_EQ(begin(Json::object()), 200);
	LAPILLI_CHECK_EQ(begin(Json::object()), 429);
	for (int i = 0; i < 30; ++i) LAPILLI_CHECK_EQ(begin(challenge("yes")), 200);
	const auto same = challenge("yes");
	for (int i = 0; i < 5; ++i) LAPILLI_CHECK_EQ(begin(same), 200);
	LAPILLI_CHECK_EQ(begin(same), 429);
	// 確認の済んでいない番号・知らない番号では広がらない。
	LAPILLI_CHECK_EQ(begin(challenge("no")), 422);
	LAPILLI_CHECK_EQ(begin(Json{{"venueChallengeId", app::random_uuid()}}), 422);
	LAPILLI_CHECK_EQ(begin(Json{{"venueChallengeId", "x"}}), 400);
	w.db.query("DELETE FROM onsite_kiosks WHERE lan_id=$1", {lan});
}

LAPILLI_TEST("composite/allowed-origins: active projects only, and whether a device proof is possible") {
	auto &w = world();
	w.db.query(R"(INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition,is_active)
	              VALUES('origins-a','origins_a','A','origins-a-client','unused','{"composite_origins":["https://one.example.test","https://two.example.test"]}',true),
	                    ('origins-b','origins_b','B','origins-b-client','unused','{"composite_origins":["https://two.example.test"]}',true),
	                    ('origins-c','origins_c','C','origins-c-client','unused','{"composite_origins":["https://off.example.test"]}',false),
	                    ('origins-d','origins_d','D','origins-d-client','unused','{"composite_origins":["http://plain.example.test"]}',true))");
	const std::string path = "/api/auth/composite/allowed-origins";
	const auto reply = get(path);
	LAPILLI_CHECK(reply.status == 200 && reply.body.size() == 2 && reply.body.at("deviceProof") == false); // 127.0.0.1 から直接
	int one = 0, two = 0;
	for (const auto &origin : reply.body.at("origins")) {
		one += origin == "https://one.example.test";
		two += origin == "https://two.example.test";
		LAPILLI_CHECK(origin != "https://off.example.test" && origin != "http://plain.example.test");
	}
	LAPILLI_CHECK(one == 1 && two == 1);
	LAPILLI_CHECK(request(http::verb::get, path, "", "", "", "", "", "", "192.0.2.31").body.at("deviceProof") == true);
	LAPILLI_CHECK(request(http::verb::post, path, "{}", "").status == 404);
	w.db.query("DELETE FROM managed_projects WHERE key LIKE 'origins-%'");
}

LAPILLI_TEST("browser composite: passkey, registered device P-256 proof, service grant and root revocation") {
	auto &w = world();
	auto sample = lapilli::json::parse(device_proof_samples);
	const std::string root = "/api/auth/passkey/", origin = "http://localhost:5173", ip = "192.0.2.31";
	auto call = [&](const std::string &op, const Json &p, std::string address = "192.0.2.31") {
		return request(http::verb::post, root + op, p.dump(), "", origin, "", "", "", address);
	};
	auto enroll = call("signup-begin", Json::object()).body;
	auto sid = enroll.at("signupId").get<std::string>();
	auto key = "passkey:signup:" + sid;
	auto pending = lapilli::json::parse(w.redis.get(key).value());
	auto user = pending.at("userId").get<std::string>();
	pending["challenge"] = sample.at("registration");
	w.redis.set_ex(key, pending.dump(), 300);
	auto challenge = pkce_challenge(pkce_verifier);
	auto signup = call("composite-signup-finish",
	                   Json{{"signupId", sid}, {"response", sample.at("create")}, {"code_challenge", challenge}});
	LAPILLI_CHECK(signup.status == 201 && signup.body.size() == 1 && signup.body.contains("authCode"));
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM refresh_sessions WHERE user_id=$1", {user}).empty());
	auto exchange = [&](const Json &result) {
		return Json{{"code", result.at("authCode")}, {"code_verifier", pkce_verifier}}.dump();
	};
	auto self = request(http::verb::post, "/api/auth/exchange/self", exchange(signup.body), "", origin);
	LAPILLI_CHECK(self.status == 200 && self.body.contains("refreshToken"));
	w.db.query("UPDATE users SET access_status='active' WHERE id=$1", {user});
	w.db.query(R"(INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition)
	    VALUES('pop','pop','Proof','pop-client','unused',
	    '{"hub_url":"https://hub.example.test","composite_origins":["https://pop.example.test"]}'))");
	w.db.query(R"(INSERT INTO user_service_consents(user_id,subject_kind,subject_key,declaration_version,granted,denied)
	    VALUES($1,'project','pop',1,'["identity.basic"]','[]'))",
	           {user});
	Json input{{"client_id", "pop-client"},    {"target", "https://pop.example.test"},
	           {"targetMode", "post_message"}, {"state", std::string(32, 's')},
	           {"code_challenge", challenge},  {"devicePublicKey", sample.at("devicePublicKey")}};
	LAPILLI_CHECK(call("composite-login-begin", input, "").status == 403);
	LAPILLI_CHECK(call("composite-login-begin", input, "127.0.0.1").status == 403);
	auto bad = input;
	bad["devicePublicKey"] = std::string(122, 'a');
	LAPILLI_CHECK(call("composite-login-begin", bad).status == 400);
	auto start = call("composite-login-begin", input);
	LAPILLI_CHECK(start.status == 200);
	auto owner = start.body.at("challengeOwner").get<std::string>();
	key = "passkey:challenge:login:" + owner;
	auto login = lapilli::json::parse(w.redis.get(key).value());
	LAPILLI_CHECK(login.at("intent").at("devicePublicKey") == input.at("devicePublicKey"));
	login["challenge"] = sample.at("login");
	w.redis.set_ex(key, login.dump(), 300);
	auto finish = input;
	finish["challengeOwner"] = owner;
	finish["response"] = sample.at("assertion");
	auto result = call("composite-login-finish", finish);
	LAPILLI_CHECK(result.status == 200 && result.body.contains("deviceId") && result.body.contains("authCode"));
	LAPILLI_CHECK(!result.body.contains("accessToken") && result.raw[http::field::set_cookie].empty());
	input.erase("devicePublicKey");
	input["deviceId"] = result.body.at("deviceId");
	auto nonce = sample.at("nonce").get<std::string>();
	auto issue = [&]() {
		auto b = call("device-proof-begin", input);
		LAPILLI_CHECK(b.status == 200);
		std::string prefix = "composite:device:proof:";
		auto intent = w.redis.getdel(prefix + b.body.at("challenge").get<std::string>()).value();
		auto tag = lapilli::crypto::base64url_encode(
		    lapilli::crypto::hmac_sha256(w.config.device_keys->master, std::string("composite-device-ip") + '\0' + ip));
		auto expected = Json::array({input.at("deviceId"), tag, "pop", input.at("target"), challenge,
		                             input.at("target"), "post_message", input.at("state")});
		LAPILLI_CHECK(lapilli::json::parse(intent) == expected);
		w.redis.set_ex(prefix + nonce, intent, 60);
		auto proof = input;
		proof["challenge"] = nonce;
		proof["signature"] = sample.at("signature");
		return proof;
	};
	// A proof-backed row is only valid for its service. It never authorizes an ordinary user JWT.
	auto deviceId = input.at("deviceId").get<std::string>();
	auto authRow = w.db.query("SELECT authentication FROM device_credentials WHERE id=$1", {deviceId});
	Json claims{{"sub", user},
	            {"role", "general"},
	            {"tokenType", "user_access"},
	            {"authEpoch", 0},
	            {"mfaRevision", 0},
	            {"deviceId", deviceId},
	            {"authentication", lapilli::json::parse(*authRow.rows.front()[0])}};
	auto userJwt = core::jwt::sign_hs256(claims, w.config.jwt_secret, core::now_ms() / 1000, 900);
	LAPILLI_CHECK(get("/api/auth/me", "Bearer " + userJwt).status == 401);
	w.db.query("INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition) "
	           "SELECT 'pop-other','pop_other','Other','pop-other-client','unused',schema_definition "
	           "FROM managed_projects WHERE key='pop'");
	auto wrongProject = issue();
	wrongProject["client_id"] = "pop-other-client";
	LAPILLI_CHECK(call("device-proof-finish", wrongProject).status == 401);
	auto expired = issue();
	w.redis.del({"composite:device:proof:" + nonce});
	LAPILLI_CHECK(call("device-proof-finish", expired).status == 401);
	auto proof = issue();
	LAPILLI_CHECK(call("device-proof-finish", proof, "192.0.2.32").status == 401);
	LAPILLI_CHECK(call("device-proof-finish", proof).status == 401);
	proof = issue();
	proof["state"] = std::string(32, 't');
	LAPILLI_CHECK(call("device-proof-finish", proof).status == 401);
	proof = issue();
	proof["signature"] = std::string(86, 'A');
	LAPILLI_CHECK(call("device-proof-finish", proof).status == 401);
	proof = issue();
	auto verified = call("device-proof-finish", proof);
	LAPILLI_CHECK(verified.status == 200 && verified.body.contains("authCode"));
	LAPILLI_CHECK(call("device-proof-finish", proof).status == 401);
	auto client = "Bearer " + w.project_token("pop-client", "pop", 0);
	auto service = post("/api/auth/exchange", exchange(verified.body), client);
	LAPILLI_CHECK(service.status == 200 && service.body.at("user").at("id") == user);
	auto session =
	    Json{{"projectToken", service.body.at("projectToken")}, {"sessionBinding", std::string(43, 'd')}}.dump();
	LAPILLI_CHECK(post("/api/auth/service/bind", session, client).status == 200);
	proof = issue();
	w.db.query("UPDATE passkeys SET revoked_at=now() WHERE user_id=$1", {user});
	LAPILLI_CHECK(call("device-proof-finish", proof).status == 401);
	LAPILLI_CHECK(post("/api/auth/service/check", session, client).status == 401);
}

LAPILLI_TEST("new device: proof, stale approval, failed registration retry and single join") {
	auto &w = world();
	auto owner = app::random_uuid();
	w.db.query(
	    "INSERT INTO users(id,login,display_name,role,access_status) VALUES($1,'newdev','Home','general','active')",
	    {owner});
	std::string base = "/api/federation/", signup = "/api/auth/passkey/signup-";
	auto sample = lapilli::json::parse(self_recovery_samples).at(0);
	auto approve = [&]() {
		auto auth = current_token(owner);
		auto created = post(base + "request-create", "{}").body;
		auto url = created.at("approveUrl").get<std::string>(), id = created.at("requestId").get<std::string>();
		LAPILLI_CHECK(
		    post(base + "request-claim", Json{{"token", url.substr(url.find("#t=") + 3)}}.dump(), auth).status == 200);
		auto action = Json{{"requestId", id}, {"code", created.at("code")}}.dump();
		LAPILLI_CHECK(post(base + "request-approve", action, auth).status == 403);
		auto proof = app::issue_action_proof(
		    w.redis, {owner, app::http_action_binding(auth.substr(7)), "federation.approve", id});
		LAPILLI_CHECK(
		    request(http::verb::post, base + "request-approve", action, auth, "", proof.at("proof").get<std::string>())
		        .status == 200);
		return Json{{"requestId", id}, {"deviceSecret", created.at("deviceSecret")}};
	};
	auto transfer = approve();
	auto attempt = [&]() {
		auto start = post(signup + "begin", "{}").body;
		auto sid = start.at("signupId").get<std::string>(), key = "passkey:signup:" + sid;
		auto reg = lapilli::json::parse(w.redis.get(key).value());
		reg["challenge"] = sample.at("create");
		w.redis.set_ex(key, reg.dump(), 300);
		return Json{{"signupId", sid}, {"response", sample.at("registration")}, {"federation", transfer}};
	};
	auto finish = [&](const Json &body) { return post(signup + "finish", body.dump()); };
	auto first = attempt();
	auto bad = first;
	bad["federation"]["deviceSecret"] = std::string(43, 'x');
	LAPILLI_CHECK(finish(bad).status == 404);
	bad = first;
	bad["venueChallengeId"] = app::random_uuid();
	LAPILLI_CHECK(finish(bad).status == 400);
	auto oldkey = "passkey:signup:" + first.at("signupId").get<std::string>();
	LAPILLI_CHECK(w.redis.get(oldkey).has_value());
	auto req = "federation:join:req:" + transfer.at("requestId").get<std::string>();
	auto saved = w.redis.get(req).value();
	auto legacy = lapilli::json::parse(saved);
	legacy.erase("approvalState");
	w.redis.set_ex(req, legacy.dump(), 600);
	LAPILLI_CHECK(finish(first).status == 409 && w.redis.get(oldkey).has_value());
	LAPILLI_CHECK(w.redis.get(req) == legacy.dump());
	LAPILLI_CHECK(!w.redis.get("federation:join:done:" + transfer.at("requestId").get<std::string>()));
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM account_federation_members WHERE user_id=$1", {owner}).empty());
	legacy["expiresAt"] = core::now_ms() - 1;
	w.redis.set_ex(req, legacy.dump(), 600);
	// Node app.ts omits 410 from STATUS_TEXT. Preserve the HTTP mapping and the specific error code.
	auto expired = finish(first);
	LAPILLI_CHECK(expired.status == 410 && expired.body.at("code") == "federation_join_expired");
	LAPILLI_CHECK(w.redis.get(oldkey).has_value());
	w.redis.set_ex(req, saved, 600);
	w.db.query("UPDATE users SET auth_epoch=auth_epoch+1 WHERE id=$1", {owner});
	LAPILLI_CHECK(finish(first).status == 409);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM account_federation_members WHERE user_id=$1", {owner}).empty());
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM passkeys WHERE credential_id=$1",
	                         {sample.at("registration").at("id").get<std::string>()})
	                  .empty());
	transfer = approve();
	auto invalid = attempt();
	invalid["response"] = Json::object();
	LAPILLI_CHECK(finish(invalid).status == 400);
	auto id = transfer.at("requestId").get<std::string>();
	LAPILLI_CHECK(!w.redis.get("federation:join:done:" + id));
	auto valid = attempt();
	auto result = finish(valid);
	LAPILLI_CHECK(result.status == 201);
	auto user = result.body.at("user");
	LAPILLI_CHECK(user.at("displayName") == "Home" && user.at("federated") == true &&
	              user.at("needsProfile") == false && user.at("registrationOrigin").is_null());
	LAPILLI_CHECK(get("/api/auth/me", "Bearer " + result.body.at("accessToken").get<std::string>()).status == 200);
	LAPILLI_CHECK(
	    w.db.query("SELECT 1 FROM users u JOIN account_federation_members m ON u.id=m.user_id "
	               "JOIN account_federations f ON f.id=m.federation_id WHERE u.id=$1 AND m.joined_via='qr_new_device' "
	               "AND f.primary_user_id=$2 AND u.display_name_source='federation' AND u.registration_origin IS NULL",
	               {user.at("id").get<std::string>(), owner})
	        .size() == 1);
	LAPILLI_CHECK(finish(valid).status == 409);
	LAPILLI_CHECK(post(base + "request-status", transfer.dump()).body.at("state") == "completed");
}

LAPILLI_TEST("unlink: provider and bearer proof, revoked credential, one final alert and no replay") {
	auto &w = world();
	auto user = app::random_uuid();
	w.db.query("INSERT INTO users(id,login,display_name,role,access_status,github_id,google_id,google_verified_email,"
	           "google_scopes,discord_id,discord_username) VALUES($1,'unlink','Local','general','active',"
	           "42420,'local-google','local@example.test','[]','local-discord','local')", {user});
	w.db.query("INSERT INTO login_alert_targets(id,user_id,channel,address,verified_at) "
	           "VALUES(gen_random_uuid(),$1,'google','local@example.test',now()),"
	           "(gen_random_uuid(),$1,'discord','local-discord',NULL)", {user});
	auto add_key = [&]() {
		w.db.query("INSERT INTO passkeys(id,user_id,credential_id,public_key) VALUES(gen_random_uuid(),$1,$2,"
		           "decode('00','hex'))", {user, app::random_uuid()});
	};
	add_key();
	auto token = current_token(user);
	auto proof = [&](const std::string &provider) {
		return app::issue_action_proof(w.redis, {user, app::http_action_binding(token.substr(7)), "oauth.unlink", provider})
		    .at("proof").get<std::string>();
	};
	auto unlink = [&](const std::string &provider, const std::string &ticket) {
		return request(http::verb::post, "/api/auth/unlink", Json{{"provider", provider}}.dump(), token, "", ticket);
	};
	LAPILLI_CHECK(post("/api/auth/unlink", "{}").status == 401);
	LAPILLI_CHECK(unlink("unsupported", "").status == 400);
	LAPILLI_CHECK(unlink("google", "").status == 403);
	LAPILLI_CHECK(unlink("google", proof("discord")).status == 403);
	auto stale = proof("google");
	w.db.query("UPDATE passkeys SET revoked_at=now() WHERE user_id=$1", {user});
	LAPILLI_CHECK(unlink("google", stale).status == 403);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM users u JOIN login_alert_targets t ON t.user_id=u.id WHERE u.id=$1 "
	                         "AND u.google_id IS NOT NULL AND t.removed_at IS NULL", {user}).size() == 2);
	add_key();
	LAPILLI_CHECK(unlink("google", stale).status == 403);
	auto valid = proof("google");
	LAPILLI_CHECK(unlink("google", valid).status == 200 && unlink("google", valid).status == 403);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM users WHERE id=$1 AND google_id IS NULL AND google_verified_email IS NULL "
	                         "AND google_scopes IS NULL AND github_id IS NOT NULL AND discord_id IS NOT NULL", {user}).size() == 1);
	LAPILLI_CHECK(unlink("github", proof("github")).status == 200);
	LAPILLI_CHECK(unlink("discord", proof("discord")).status == 200);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM users WHERE id=$1 AND github_id IS NULL AND discord_id IS NULL "
	                         "AND discord_username IS NULL", {user}).size() == 1);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM login_alert_targets WHERE user_id=$1 AND removed_at IS NULL", {user}).empty());
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM security_events e JOIN notification_outbox o ON o.event_id=e.id "
	                         "WHERE e.user_id=$1 AND e.kind='alert_target.removed' AND o.channel='relay'", {user}).size() == 1);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM notification_outbox WHERE channel='google'").empty());
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM security_events WHERE user_id=$1 AND kind='alert_target.removed'",
	                         {user}).size() == 1);
}

LAPILLI_TEST("recovery without a dedicated key: no issuance, registration, confirmation or state changes") {
	auto &w = world();
	auto config = w.config;
	config.recovery_key.reset();
	app::SessionStore sessions(w.redis, w.db, config);
	app::Dispatcher dispatcher(w.db, sessions, config);
	app::SessionRegistry registry;
	app::ProjectRegistry projects;
	app::ProjectDispatcher project_dispatcher;
	app::WsServer server({config, w.db, w.redis, sessions, dispatcher, registry, projects, project_dispatcher});
	auto port = server.listen("127.0.0.1", 0);
	server.start();
	auto user = app::random_uuid();
	w.db.query("INSERT INTO users(id,login,display_name,role,access_status) VALUES($1,'nokey','Test','general','active')",
	           {user});
	auto auth = current_token(user);
	auto send = [&](const std::string &op) {
		return request(http::verb::post, "/api/auth/passkey/recovery-" + op, "{}", auth, "", "", "", "", "", port);
	};
	for (auto op : {"code-issue", "code-begin", "code-finish", "confirm-begin", "confirm-finish"}) {
		auto reply = send(op);
		LAPILLI_CHECK(reply.status == 501 && !reply.body.contains("options") && !reply.body.contains("accessToken"));
	}
	LAPILLI_CHECK(send("code-status").status == 200);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM users WHERE id=$1 AND auth_epoch=0 AND recovery_generation=0 "
	                         "AND NOT EXISTS(SELECT 1 FROM user_recovery_codes WHERE user_id=$1) "
	                         "AND NOT EXISTS(SELECT 1 FROM recovery_requests WHERE user_id=$1)", {user}).size() == 1);
}

LAPILLI_TEST("self recovery: issue, reissue, conflict, waiting, hold, generation, promotion and revocation") {
	auto &w = world();
	auto user = app::random_uuid(), prior = app::random_uuid(), device = app::random_uuid();
	w.db.query(
	    "INSERT INTO users(id,login,display_name,role,access_status) VALUES($1,'recoverme','Test','general','active')",
	    {user});
	w.db.query("INSERT INTO passkeys(id,user_id,credential_id,public_key) VALUES($1,$2,'prior-key','unused')",
	           {prior, user});
	w.db.query("INSERT INTO "
	           "device_credentials(id,user_id,root_passkey_id,client_kind,token_key_id,current_secret_hash,expires_at) "
	           "VALUES($1,$2,$3,'browser','fixture','unused',now()+interval '1 day')",
	           {device, user, prior});
	w.db.query("INSERT INTO refresh_sessions(id,user_id,refresh_token,expires_at) "
	           "VALUES($1,$2,'prior-session',now()+interval '1 day')",
	           {app::random_uuid(), user});
	auto token = current_token(user);
	std::string root = "/api/auth/passkey/recovery-";
	auto issue = [&](const std::string &proof = "") {
		return request(http::verb::post, root + "code-issue", "{}", token, "", proof);
	};
	auto begin = [&](const Json &code) { return post(root + "code-begin", Json{{"code", code}}.dump()); };
	LAPILLI_CHECK(post(root + "code-issue", "{}").status == 401);
	auto initial = issue();
	LAPILLI_CHECK(initial.status == 201 && issue().status == 403);
	auto proof =
	    app::issue_action_proof(w.redis, {user, app::http_action_binding(token.substr(7)), "recovery_code.issue", user})
	        .at("proof")
	        .get<std::string>();
	// A valid ceremony cached before rotation cannot create a candidate after rotation.
	auto pending = begin(initial.body.at("code"));
	auto stale_id = pending.body.at("ceremonyId").get<std::string>();
	auto stale_key = "passkey:recovery-code:" + stale_id;
	auto stale = lapilli::json::parse(w.redis.get(stale_key).value());
	auto fixture = lapilli::json::parse(self_recovery_samples).at(1);
	stale["challenge"] = fixture.at("create");
	w.redis.set_ex(stale_key, stale.dump(), 300);
	auto replacement = issue(proof);
	LAPILLI_CHECK(replacement.status == 201 && issue(proof).status == 403);
	LAPILLI_CHECK(begin(initial.body.at("code")).status == 401);
	Json old{{"ceremonyId", stale_id}, {"response", fixture.at("registration")}};
	LAPILLI_CHECK(post(root + "code-finish", old.dump()).status == 401 && !w.redis.get(stale_key));
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM passkey_candidates WHERE user_id=$1", {user}).empty());
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM recovery_requests WHERE user_id=$1", {user}).empty());
	auto samples = lapilli::json::parse(self_recovery_samples);
	auto start = [&](const Json &code, const Json &sample) {
		auto b = begin(code);
		LAPILLI_CHECK(b.status == 200);
		auto id = b.body.at("ceremonyId").get<std::string>(), key = "passkey:recovery-code:" + id;
		auto record = lapilli::json::parse(w.redis.get(key).value());
		LAPILLI_CHECK(record.size() == 5 && record.at("userId") == user &&
		              record.at("challenge") == b.body.at("options").at("challenge"));
		record["challenge"] = sample.at("create");
		w.redis.set_ex(key, record.dump(), 300);
		auto body = Json{{"ceremonyId", id}, {"response", sample.at("registration")}}.dump();
		auto done = post(root + "code-finish", body);
		LAPILLI_CHECK(done.status == 202 && done.body.at("pending") == true && !done.body.contains("accessToken"));
		LAPILLI_CHECK(post(root + "code-finish", body).status == 401);
	};
	start(replacement.body.at("code"), samples.at(1));
	auto conflict = begin(replacement.body.at("code"));
	LAPILLI_CHECK(conflict.status == 409 && conflict.body.at("code") == "recovery_conflict");
	LAPILLI_CHECK(begin(replacement.body.at("code")).status == 401);
	LAPILLI_CHECK(
	    w.db.query(
	            "SELECT 1 FROM recovery_requests r JOIN passkey_candidates c ON c.id=r.candidate_id WHERE r.user_id=$1 "
	            "AND r.cancelled_at IS NOT NULL AND c.revoked_at IS NOT NULL",
	            {user})
	        .size() == 1);
	auto next = issue();
	LAPILLI_CHECK(next.status == 201);
	start(next.body.at("code"), samples.at(2));
	auto same = [&]() {
		return w.db.query(
		               "SELECT 1 FROM users u JOIN recovery_requests r ON u.id=r.user_id JOIN passkey_candidates c ON "
		               "c.id=r.candidate_id "
		               "JOIN passkeys p ON p.user_id=u.id JOIN device_credentials d ON d.user_id=u.id "
		               "JOIN user_recovery_codes q ON q.id=r.recovery_code_id WHERE u.id=$1 AND r.cancelled_at IS NULL "
		               "AND r.completed_at IS NULL AND c.promoted_at IS NULL AND c.revoked_at IS NULL AND p.revoked_at "
		               "IS NULL "
		               "AND d.revoked_at IS NULL AND q.used_at IS NULL AND q.revoked_at IS NULL AND u.auth_epoch=0",
		               {user})
		           .size() == 1;
	};
	auto confirmation = [&](int index = 2) {
		auto b = post(root + "confirm-begin", "{}");
		auto id = b.body.at("confirmId").get<std::string>(), key = "passkey:recovery-confirm:" + id;
		LAPILLI_CHECK(w.redis.get(key) == b.body.at("options").at("challenge").get<std::string>());
		w.redis.set_ex(key, samples.at(index).at("confirm").get<std::string>(), 300);
		return Json{{"confirmId", id}, {"response", samples.at(index).at("assertion")}};
	};
	auto confirm = [&](const Json &p) { return request(http::verb::post, root + "confirm-finish", p.dump(), "", "", "", "", "", "2001:DB8::7"); };
	LAPILLI_CHECK(confirm(confirmation(1)).status == 401 && same());
	auto early = confirmation();
	auto waiting = confirm(early);
	LAPILLI_CHECK(waiting.status == 409 && waiting.body.at("code") == "recovery_waiting" && same());
	LAPILLI_CHECK(confirm(early).status == 401 && same());
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM recovery_requests WHERE user_id=$1 AND eligible_at-created_at=interval '24 "
	                         "hours' AND cancelled_at IS NULL",
	                         {user})
	                  .size() == 1);
	w.db.query("UPDATE recovery_requests SET eligible_at=now()-interval '1 second',frozen_at=now() WHERE user_id=$1 "
	           "AND cancelled_at IS NULL",
	           {user});
	LAPILLI_CHECK(confirm(confirmation()).status == 403 && same());
	w.db.query("UPDATE recovery_requests SET frozen_at=NULL,recovery_generation=recovery_generation+1 WHERE user_id=$1 "
	           "AND cancelled_at IS NULL",
	           {user});
	LAPILLI_CHECK(confirm(confirmation()).status == 401 && same());
	w.db.query("UPDATE recovery_requests SET recovery_generation=recovery_generation-1 WHERE user_id=$1 AND "
	           "cancelled_at IS NULL",
	           {user});
	auto bad = confirmation();
	bad["response"]["response"]["signature"] = samples.at(1).at("assertion").at("response").at("signature");
	LAPILLI_CHECK(confirm(bad).status == 401 && same());
	auto valid = confirmation();
	auto cached = app::random_uuid();
	w.sessions->put_session(cached, user, core::now_ms() + 60000, token.substr(7));
	LAPILLI_CHECK(w.sessions->resolve_ws_auth(std::nullopt, cached).has_value());
	auto result = confirm(valid);
	LAPILLI_CHECK(w.redis.get("session:" + cached).has_value());
	LAPILLI_CHECK(!w.sessions->resolve_ws_auth(std::nullopt, cached));
	LAPILLI_CHECK(result.status == 200 && result.body.at("recovered") == true &&
	              result.body.at("user").at("id") == user);
	LAPILLI_CHECK(confirm(valid).status == 401 && confirm(confirmation()).status == 401);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM security_events WHERE user_id=$1 AND kind='recovery.completed' AND ip='2001:db8::7'", {user}).size() == 1);
	LAPILLI_CHECK(get("/api/auth/me", token).status == 401);
	LAPILLI_CHECK(get("/api/auth/me", "Bearer " + result.body.at("accessToken").get<std::string>()).status == 200);
	LAPILLI_CHECK(begin(next.body.at("code")).status == 401);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM users u JOIN recovery_requests r ON r.user_id=u.id JOIN passkey_candidates "
	                         "c ON c.id=r.candidate_id "
	                         "JOIN user_recovery_codes q ON q.id=r.recovery_code_id JOIN passkeys p ON "
	                         "p.credential_id=c.credential_id "
	                         "WHERE u.id=$1 AND u.auth_epoch=1 AND u.mfa_revision=1 AND r.completed_at IS NOT NULL AND "
	                         "q.used_at IS NOT NULL "
	                         "AND c.promoted_at IS NOT NULL AND p.revoked_at IS NULL AND p.counter=1 AND "
	                         "u.recovery_generation=q.generation+1",
	                         {user})
	                  .size() == 1);
	LAPILLI_CHECK(w.db.query("SELECT id FROM passkeys WHERE id=$1 AND revoked_at IS NOT NULL", {prior}).size() == 1);
	LAPILLI_CHECK(
	    w.db.query("SELECT id FROM device_credentials WHERE id=$1 AND revoked_reason='recovery'", {device}).size() ==
	    1);
	LAPILLI_CHECK(w.db.query("SELECT id FROM refresh_sessions WHERE user_id=$1 AND auth_epoch=1", {user}).size() == 1);
	LAPILLI_CHECK(
	    w.db.query("SELECT id FROM refresh_sessions WHERE user_id=$1 AND refresh_token='prior-session'", {user})
	        .empty());
}

LAPILLI_TEST("Ex settings: first-party owner login and fresh UV authorize only the Concordia org bind") {
	using namespace lapilli::crypto;
	auto &w = world();
	const auto &policy = *w.config.concordia_bind;
	const auto &owner = policy.user;
	const auto origin = w.config.frontend_url;
	const auto seed = random_bytes(32);
	const auto credential = base64url_encode(random_bytes(32));
	const auto cose = "a4010103272006215820" + to_hex(core::paseto::ed25519_public_from_seed(seed));
	w.db.query("INSERT INTO users(id,login,display_name,role,access_status) VALUES($1,'bind-owner','Owner','admin','active')", {owner});
	w.db.query("INSERT INTO organizations(id,name,slug,created_by) VALUES($1,'Bind','bind-org',$2)",
	           {policy.organization, owner});
	w.db.query("INSERT INTO organization_members(organization_id,user_id,role) VALUES($1,$2,'owner')",
	           {policy.organization, owner});
	w.db.query("INSERT INTO passkeys(id,user_id,credential_id,public_key) VALUES($1,$2,$3,decode($4,'hex'))",
	           {app::random_uuid(), owner, credential, cose});

	// Sign each unpredictable server challenge with a synthetic Ed25519 authenticator.
	auto assertion = [&](const Json &begin, const std::string &source, bool uv = true) {
		auto client = Json{{"type", "webauthn.get"}, {"origin", source},
		                   {"challenge", begin.at("options").at("challenge")}}.dump();
		auto data = sha256_raw(w.config.rp_id) + std::string(1, uv ? '\x05' : '\x01') + std::string(4, '\0');
		auto message = data + sha256_raw(client);
		std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
		    EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, core::openssl_bytes(std::string_view(seed)), seed.size()),
		    EVP_PKEY_free);
		std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
		std::string signature(64, '\0');
		auto len = signature.size();
		LAPILLI_CHECK(key && ctx && EVP_DigestSignInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) == 1);
		LAPILLI_CHECK(EVP_DigestSign(ctx.get(), core::openssl_bytes(signature), &len,
		                             core::openssl_bytes(std::string_view(message)), message.size()) == 1);
		return Json{{"id", credential}, {"rawId", credential}, {"type", "public-key"},
		            {"response", {{"clientDataJSON", base64url_encode(client)}, {"authenticatorData", base64url_encode(data)},
		                          {"signature", base64url_encode(signature)}}}};
	};
	auto login = post("/api/auth/passkey/login-begin", "{}").body;
	auto logged = post("/api/auth/passkey/login-finish",
	                   Json{{"challengeOwner", login.at("challengeOwner")}, {"response", assertion(login, origin)}}.dump());
	LAPILLI_CHECK(logged.status == 200);
	const auto token = "Bearer " + logged.body.at("accessToken").get<std::string>();
	const std::string path = "/api/auth/action/concordia-bind-";
	auto disabled = w.config;
	disabled.concordia_bind.reset();
	app::AuthDeps deps{w.db, *w.sessions, disabled};
	app::AuthRequestCtx auth_ctx{};
	auth_ctx.origin = origin;
	LAPILLI_CHECK(app::run_auth_route(deps, "action/concordia-bind-begin", "{}", token, auth_ctx).status == 404);
	auto call = [&](const std::string &phase, const Json &body) {
		return request(http::verb::post, path + phase, body.dump(), token, origin);
	};
	LAPILLI_CHECK(request(http::verb::post, path+"begin", "{}", "", origin).status == 401);
	LAPILLI_CHECK(request(http::verb::post, path+"begin", "{}", current_token(owner), origin).status == 403);
	LAPILLI_CHECK(request(http::verb::post, path+"begin", "{}", current_token(user_b), origin).status == 403);
	LAPILLI_CHECK(request(http::verb::post, path+"begin", "{}", "Bearer "+w.project_token("http-client","http-svc",0), origin).status == 401);
	LAPILLI_CHECK(post(path+"begin", "{}", token).status == 403);
	LAPILLI_CHECK(request(http::verb::post, path+"begin", "{}", token, "https://other.invalid").status == 403);
	for (auto field : {"scope", "site", "sub", "target", "service", "action", "key", "valueSha256", "alg", "policy"})
		LAPILLI_CHECK(call("begin", Json{{field, "other"}}).status == 400);

	auto start = [&](const std::string &source, bool uv = true) {
		auto begin = call("begin", Json::object());
		LAPILLI_CHECK(begin.status == 200 && begin.body.at("options").at("userVerification") == "required");
		LAPILLI_CHECK(begin.body.at("target").at("site") == policy.site);
		return Json{{"ceremonyId", begin.body.at("ceremonyId")}, {"response", assertion(begin.body, source, uv)}};
	};
	LAPILLI_CHECK(call("finish", start(origin, false)).status == 403);
	LAPILLI_CHECK(call("finish", start("https://other.invalid")).status == 403);
	auto expired = start(origin);
	w.redis.del({"settings:bind:challenge:" + expired.at("ceremonyId").get<std::string>()});
	LAPILLI_CHECK(call("finish", expired).status == 403);
	auto removed = start(origin);
	w.db.query("UPDATE organization_members SET role='member' WHERE organization_id=$1", {policy.organization});
	LAPILLI_CHECK(call("finish", removed).status == 403);
	w.db.query("UPDATE organization_members SET role='owner' WHERE organization_id=$1", {policy.organization});
	const std::string approval_path = "/api/auth/action/concordia-authorize-";
	auto authorize = [&](const std::string &phase, const Json &input) {
		return request(http::verb::post, approval_path + phase, input.dump(), token, origin);
	};
	auto approval_start = [&]() {
		auto challenge = authorize("begin", Json::object());
		LAPILLI_CHECK(challenge.status == 200);
		LAPILLI_CHECK(challenge.body.at("target").at("action") == "authorize-concordia-mode");
		return Json{{"ceremonyId",challenge.body.at("ceremonyId")},{"response",assertion(challenge.body,origin)}};
	};
	LAPILLI_CHECK(request(http::verb::post, approval_path+"begin", "{}", "", origin).status == 401);
	LAPILLI_CHECK(request(http::verb::post, approval_path+"begin", "{}", current_token(owner), origin).status == 403);
	for (auto name : {"runtimeIssuer","revoked","keys","kid","public_key","site","action","scope","alg","policy"})
		LAPILLI_CHECK(authorize("begin",Json{{name,"other"}}).status == 400);
	LAPILLI_CHECK(call("finish",start(origin)).status == 409);
	auto crossed = approval_start();
	LAPILLI_CHECK(call("finish",crossed).status == 403);
	LAPILLI_CHECK(authorize("finish",crossed).status == 403);
	LAPILLI_CHECK(authorize("finish",start(origin)).status == 403);
	auto approval_body = approval_start();
	auto injected = approval_body;
	injected["runtimeIssuer"] = Json::object();
	LAPILLI_CHECK(authorize("finish",injected).status == 400);
	auto approval = authorize("finish",approval_body);
	LAPILLI_CHECK(approval.status == 200 && authorize("finish",approval_body).status == 403);
	const auto approval_token = approval.body.at("token").get<std::string>();
	auto body = start(origin);
	auto extra = body;
	extra["site"] = "other";
	LAPILLI_CHECK(call("finish", extra).status == 400);
	auto issued = call("finish", body);
	LAPILLI_CHECK(issued.status == 200 && issued.raw[http::field::cache_control] == "no-store");
	LAPILLI_CHECK(call("finish", body).status == 403);
	const auto grant = issued.body.at("token").get<std::string>();
	const auto id = issued.body.at("jti").get<std::string>();
	const Json ref{{"jti", id}};
	LAPILLI_CHECK(!id.empty() && id.size() <= 128 && grant.starts_with("v4.public."));
	// Ex 7cab606 uses this exact Portus pin, key-set parser and audience.
	auto keys = portus::parse_paseto_key_set(portus::Json::parse(
	    Json{{"keys", core::paseto::public_keys_json(w.config.paseto)}}.dump()));
	LAPILLI_CHECK(keys.keys.size() == 1);
	portus::PasetoVerifyOptions opts;
	opts.now_ms = core::now_ms();
	opts.audience = "excubitor";
	auto verified = portus::paseto_v4_public_verify(grant, keys.keys.front().key, opts);
	LAPILLI_CHECK(verified.has_value());
	auto claims = lapilli::json::parse(verified->payload.dump());
	auto iat = core::parse_iso8601(claims.at("iat").get<std::string>()).value();
	auto exp = core::parse_iso8601(claims.at("exp").get<std::string>()).value();
	LAPILLI_CHECK(iat <= *opts.now_ms && *opts.now_ms < exp && exp-iat <= 120000);
	const Json expected{{"iss","cernere"},{"aud","excubitor"},{"sub","owner"},{"kind","settings"},
	                    {"scope",Json::array({"vault:manage"})},{"service","concordia"},{"site",policy.site},
	                    {"action","bind-concordia-mode"},{"key","CONCORDIA_MODE"},{"valueSha256",sha256_hex("org")},
	                    {"jti",id},{"iat",claims.at("iat")},{"exp",issued.body.at("expiresAt")},{"kid",w.config.paseto->kid}};
	LAPILLI_CHECK(claims.size() == expected.size());
	for (auto it = expected.begin(); it != expected.end(); ++it) LAPILLI_CHECK(claims.at(it.key()) == *it);
	opts.audience = "concordia";
	LAPILLI_CHECK(!portus::paseto_v4_public_verify(grant, keys.keys.front().key, opts));
	opts.audience = "excubitor";
	opts.now_ms = exp + 1;
	LAPILLI_CHECK(!portus::paseto_v4_public_verify(grant, keys.keys.front().key, opts));
	const auto snapshot = [&](const std::string &value) {
		opts.now_ms = core::now_ms();
		auto result = portus::paseto_v4_public_verify(value,keys.keys.front().key,opts);
		LAPILLI_CHECK(result.has_value());
		const auto auth = lapilli::json::parse(result->payload.dump());
		LAPILLI_CHECK(auth.at("action") == "authorize-concordia-mode" && auth.at("jti") != id);
		for (auto name : {"iss","aud","kind","site","scope","sub","service","key","valueSha256","kid"})
			LAPILLI_CHECK(auth.at(name) == expected.at(name));
		const auto &issuer = auth.at("runtimeIssuer");
		const Json pinned{{"kid",w.config.paseto->kid},{"public_key",base64_encode(w.config.paseto->public_key)}};
		LAPILLI_CHECK(issuer.size() == 3 && issuer.at("keys").size() == 1 && issuer.at("keys").at(0).size() == 2);
		for (auto name : {"kid","public_key"}) LAPILLI_CHECK(issuer.at("keys").at(0).at(name) == pinned.at(name));
		LAPILLI_CHECK(issuer.at("validUntil") == auth.at("exp"));
		auto deadline = core::parse_iso8601(auth.at("exp").get<std::string>()).value();
		auto started = core::parse_iso8601(auth.at("iat").get<std::string>()).value();
		LAPILLI_CHECK(started <= *opts.now_ms && *opts.now_ms < deadline && deadline-started <= 120000);
		return auth;
	};
	const auto initial = snapshot(approval_token);
	LAPILLI_CHECK(initial.at("runtimeIssuer").at("revoked") == Json::array());
	LAPILLI_CHECK(!claims.contains("runtimeIssuer") && initial.at("jti") == approval.body.at("jti"));
	LAPILLI_CHECK(authorize("status",Json{{"jti",initial.at("jti")}}).body.at("active") == true);
	LAPILLI_CHECK(call("status", ref).body.at("active") == true);
	LAPILLI_CHECK(call("revoke", ref).body.at("active") == false);
	LAPILLI_CHECK(call("status", ref).body.at("active") == false);
	LAPILLI_CHECK(call("finish",start(origin)).status == 409);
	auto refreshed = authorize("finish",approval_start());
	LAPILLI_CHECK(refreshed.status == 200);
	const auto replacement = snapshot(refreshed.body.at("token").get<std::string>());
	LAPILLI_CHECK(replacement.at("runtimeIssuer").at("revoked") == Json::array({id}));
	LAPILLI_CHECK(replacement.at("iat") > initial.at("iat") && replacement.at("exp") >= initial.at("exp"));
	auto again = call("finish", start(origin));
	LAPILLI_CHECK(again.status == 200 && again.body.at("jti") != id);
	// Refuse overflow rather than dropping any previously revoked grant.
	w.db.query("INSERT INTO security_events(id,user_id,kind,severity,detail) "
	           "SELECT gen_random_uuid(),$1,'settings.concordia.revoked','high',jsonb_build_object('grant',gen_random_uuid()) "
	           "FROM generate_series(1,128)", {owner});
	LAPILLI_CHECK(authorize("finish",approval_start()).status == 409);
	auto last = start(origin);
	w.db.query("UPDATE passkeys SET revoked_at=now() WHERE user_id=$1", {owner});
	LAPILLI_CHECK(call("status", Json{{"jti", again.body.at("jti")}}).body.at("active") == false);
	LAPILLI_CHECK(call("finish", last).status == 403);
	w.db.query("UPDATE users SET auth_epoch=auth_epoch+1 WHERE id=$1", {owner});
	LAPILLI_CHECK(call("begin", Json::object()).status == 401);
}

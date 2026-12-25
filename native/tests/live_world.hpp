// Domain: native-live-verification
#pragma once
// 実際の Postgres / Redis と 127.0.0.1 の C++ サーバで動かす live テストの土台。外の相手だけは決めた応答 (FakeNetwork)。
// テストごとに、足りない行と設定を prepare で足す。1 つの実行ファイルに World は 1 つ。

#include <concepts>
#include <filesystem>
#include <functional>
#include <memory>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>

#include "app/auth_code.hpp"
#include "app/chain_service.hpp"
#include "app/passkey.hpp"
#include "app/ws_server.hpp"
#include "core/integer.hpp"
#include "core/jwt.hpp"
#include "core/rsa.hpp"
#include "core/time.hpp"
#include "external_fixture.hpp"
#include "io/migrate.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/test/check.hpp"
#include "live_env.hpp"

namespace cr::test {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
using tcp = asio::ip::tcp;

inline const std::string admin = "aaaaaaaa-0000-4000-8000-000000000001";
inline const std::string alice = "bbbbbbbb-0000-4000-8000-000000000002";
inline const std::string bob = "cccccccc-0000-4000-8000-000000000003";
inline const std::string frontend = "https://id.example.test";

struct World {
	app::Config config;
	io::PgPool db{test::env_or_empty("CR_TEST_DATABASE_URL")};
	io::Redis redis{io::parse_redis_url(test::env_or_empty("CR_TEST_REDIS_URL"), std::nullopt)};
	test::FakeNetwork network;
	app::External external{network.outbound()};
	core::rsa::Key key = core::rsa::Key::generate();
	std::unique_ptr<app::SessionStore> sessions;
	app::SessionRegistry registry;
	app::ProjectRegistry projects;
	app::ProjectDispatcher project_dispatcher;
	std::unique_ptr<app::Dispatcher> dispatcher;
	std::unique_ptr<app::glab::Runtime> glab; // prepare で作れば webhook が使える
	std::unique_ptr<app::chain::Service> chains; // prepare で操作を足せる
	std::unique_ptr<app::WsServer> server;
	unsigned short port = 0;

	/** prepare は migration の後、サーバを動かす前に 1 回呼ぶ (設定・行・module を足す)。 */
	explicit World(const std::function<void(World&)>& prepare = {}) {
		config.database_url = test::env_or_empty("CR_TEST_DATABASE_URL");
		config.jwt_secret = "live-world-secret";
		config.frontend_url = frontend;
		config.is_development = false;
		config.trusted_proxies.insert("127.0.0.1");
		redis.command({"FLUSHDB"});
		db.exec_script("DROP SCHEMA IF EXISTS public CASCADE; CREATE SCHEMA public;");
		const std::filesystem::path migrations = test::env_or_empty("CR_MIGRATIONS_DIR");
		io::run_migrations(db, migrations, [](const std::string&) {}, io::skipped_migrations_from(migrations, test::kFreshDbSkip));
		for (const auto& [id, login, role] : {std::tuple{admin, "root", "admin"}, {alice, "alice", "general"}, {bob, "bob", "general"}}) {
			db.query("INSERT INTO users (id, login, display_name, role, access_status) VALUES ($1, $2, $2, $3, 'active')", {id, std::string(login), std::string(role)});
		}
		sessions = std::make_unique<app::SessionStore>(redis, db, config);
		dispatcher = std::make_unique<app::Dispatcher>(db, *sessions, config);
		app::register_commands(*dispatcher);
		app::register_project_ws_commands(project_dispatcher);
		chains = std::make_unique<app::chain::Service>(db, config, *dispatcher);
		registry.on_user_closed([this](const std::string& user) { chains->desk().revoke(user); });
		if (prepare) prepare(*this);
		chains->start();
		// 前のテストのプロセスが持っていた記録の置き場は、少し遅れて空く。
		for (int i = 0; i < 100 && !chains->desk().serving(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
		server = std::make_unique<app::WsServer>(
		    app::ServerDeps{config, db, redis, *sessions, *dispatcher, registry, projects, project_dispatcher, nullptr, &external, glab.get(), chains.get()});
		port = server->listen("127.0.0.1", 0);
		server->start();
	}

	std::string token_for(const std::string& user) {
		const auto rows = db.query("SELECT role, auth_epoch, mfa_revision FROM users WHERE id = $1", {user});
		const Json claims{{"sub", user}, {"role", *rows.at(0, "role")}, {"authEpoch", cr::core::require_integer<std::int64_t>(*rows.at(0, "auth_epoch"))},
		                  {"mfaRevision", cr::core::require_integer<std::int64_t>(*rows.at(0, "mfa_revision"))}, {"tokenType", "user_access"}};
		return core::jwt::sign_hs256(claims, config.jwt_secret, core::now_ms() / 1000, 900);
	}

	/** /auth のコマンド。proof_resource があれば、その場で発行した操作の確認を付ける。 */
	Json command(const std::string& user, const std::string& module, const std::string& action, const Json& payload,
	             const std::string& proof_resource = {}) {
		const std::string session = "session-" + user;
		sessions->put_session(session, user, core::now_ms() + 600'000, token_for(user));
		app::UserFullState state;
		state.user_id = user;
		state.session_id = session;
		sessions->set_user_state(state);
		std::string proof;
		if (!proof_resource.empty()) {
			proof = app::issue_action_proof(redis, {user, "ws:" + session, module + "." + action, proof_resource}).at("proof").get<std::string>();
		}
		return dispatcher->dispatch(user, session, module, action, payload, proof);
	}

	std::string column(const std::string& user, const std::string& name) {
		const auto rows = db.query("SELECT " + name + "::text FROM users WHERE id = $1", {user});
		return rows.empty() ? "(gone)" : rows.rows[0][0].value_or("");
	}

	[[nodiscard]] std::string sign(const Json& claims) const { return core::rsa::sign_jwt(claims, key, "kid-1", core::now_ms() / 1000, 600); }
	[[nodiscard]] Json jwks() const {
		Json jwk = key.public_jwk();
		jwk.update(Json{{"kid", "kid-1"}, {"alg", "RS256"}, {"use", "sig"}});
		return Json{{"keys", Json::array({jwk})}};
	}
};

/** 各テストのファイルで定義する。 */
World& world();

/** 失敗の "status 文言"。成功なら "ok"。 */
template <std::invocable Fn>
std::string refusal(Fn&& run) {
	try {
		run();
	} catch (const app::AppError& e) {
		return std::to_string(e.status()) + " " + e.what();
	}
	return "ok";
}

// ── HTTP ──

struct Reply {
	int status = 0;
	Json body;
	std::string location, cookie;
	[[nodiscard]] std::string error() const { return body.is_object() && body.contains("error") ? body.at("error").get<std::string>() : ""; }
};
using Headers = std::vector<std::pair<std::string, std::string>>;

inline Reply request(http::verb verb, const std::string& target, const Headers& headers = {}, const std::string& body = {}) {
	asio::io_context io;
	tcp::socket socket(io);
	socket.connect({asio::ip::make_address("127.0.0.1"), world().port});
	http::request<http::string_body> req{verb, target, 11};
	req.set(http::field::host, "127.0.0.1");
	for (const auto& [name, value] : headers) req.set(name, value);
	req.body() = body;
	req.prepare_payload();
	http::write(socket, req);
	beast::flat_buffer buffer;
	http::response<http::string_body> raw;
	http::read(socket, buffer, raw);
	return {static_cast<int>(raw.result_int()), lapilli::json::try_parse(raw.body()).value_or(Json()), std::string(raw["Location"]),
	        std::string(raw["Set-Cookie"])};
}

} // namespace cr::test

// 外部の本人確認を端から端まで (実際の Postgres / Redis、127.0.0.1 の C++ サーバ、外の相手だけは決めた応答):
// アカウント連携の開始と callback、edge_idp の管理、Cloudflare Access の assertion によるログインと利用者の解決。
// server/tests/{auth/oauth-link,auth/oauth-state,auth/edge-*,project/edge-bindings-input} の振る舞いを移した。

#include <filesystem>
#include <future>
#include <memory>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>

#include "app/auth_code.hpp"
#include "app/edge_login.hpp"
#include "app/enterprise_session.hpp"
#include "app/google_oidc.hpp"
#include "app/passkey.hpp"
#include "app/ws_server.hpp"
#include "core/jwt.hpp"
#include "core/rsa.hpp"
#include "core/time.hpp"
#include "external_fixture.hpp"
#include "io/migrate.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/test/check.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"
#include "live_env.hpp"

using namespace cr;
namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
using tcp = asio::ip::tcp;
using test::Json;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

namespace {

const std::string admin = "aaaaaaaa-0000-4000-8000-000000000001";
const std::string alice = "bbbbbbbb-0000-4000-8000-000000000002";
const std::string bob = "cccccccc-0000-4000-8000-000000000003";
const std::string carol = "dddddddd-0000-4000-8000-000000000004"; // 有効なパスキーがある
const std::string hub = "corp-hub";
const std::string hub_origin = "https://hub.example.test";
const std::string team = "example.cloudflareaccess.com";
const std::string cf_certs = "https://" + team + "/cdn-cgi/access/certs";
const std::string cf_identity = "https://" + team + "/cdn-cgi/access/get-identity";
const std::string google_certs = "https://www.googleapis.com/oauth2/v3/certs";
const std::string google_token = "https://oauth2.googleapis.com/token";
const std::string github_token = "https://github.com/login/oauth/access_token";
const std::string github_user = "https://api.github.com/user";
const std::string discord_token = "https://discord.com/api/oauth2/token";
const std::string discord_user = "https://discord.com/api/users/@me";
const std::string frontend = "https://id.example.test";
const std::string verifier(43, 'v');

std::string s256(const std::string& text) { return lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(text)); }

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
	std::unique_ptr<app::WsServer> server;
	unsigned short port = 0;

	World() {
		config.jwt_secret = "live-external-secret";
		config.frontend_url = frontend;
		config.is_development = false;
		config.trusted_proxies.insert("127.0.0.1");
		const auto& c = test::external_data().at("link").at("config");
		const auto client = [&c](const std::string& name) {
			return app::Config::OAuthClient{c.at(name + "ClientId").get<std::string>(), c.at(name + "ClientSecret").get<std::string>(),
			                                c.at(name + "RedirectUri").get<std::string>()};
		};
		config.github = client("github");
		config.google = client("google");
		config.discord = client("discord");
		redis.command({"FLUSHDB"});
		db.exec_script("DROP SCHEMA IF EXISTS public CASCADE; CREATE SCHEMA public;");
		const std::filesystem::path migrations = test::env_or_empty("CR_MIGRATIONS_DIR");
		io::run_migrations(db, migrations, [](const std::string&) {}, io::skipped_migrations_from(migrations, test::kFreshDbSkip));
		for (const auto& [id, login, role] : {std::tuple{admin, "root", "admin"}, {alice, "alice", "general"}, {bob, "bob", "general"}, {carol, "carol", "general"}}) {
			db.query("INSERT INTO users (id, login, display_name, role, access_status) VALUES ($1, $2, $2, $3, 'active')", {id, std::string(login), std::string(role)});
		}
		db.query("INSERT INTO passkeys (id, user_id, credential_id, public_key) VALUES (gen_random_uuid(), $1, 'cred-carol', '\\x00')", {carol});
		db.query("INSERT INTO managed_projects (key, storage_slug, name, client_id, client_secret_hash, schema_definition) VALUES "
		         "($1, 'corp_hub', 'Hub', 'hub-client', 'x', $2::jsonb), ('other', 'other', 'Other', 'other-client', 'x', $2::jsonb)",
		         {hub, R"({"hub_url":"https://hub.example.test","composite_origins":["https://hub.example.test"],"profile_access":{"read":["bio"]},)"
		               R"("user_data":{"columns":{"nick":{"type":"text"}}}})"});
		db.query("CREATE TABLE project_data_corp_hub (user_id uuid PRIMARY KEY, nick text)");
		sessions = std::make_unique<app::SessionStore>(redis, db, config);
		dispatcher = std::make_unique<app::Dispatcher>(db, *sessions, config);
		app::register_commands(*dispatcher);
		app::register_project_ws_commands(project_dispatcher);
		server = std::make_unique<app::WsServer>(
		    app::ServerDeps{config, db, redis, *sessions, *dispatcher, registry, projects, project_dispatcher, {}, nullptr, &external});
		port = server->listen("127.0.0.1", 0);
		server->start();
	}

	std::string token_for(const std::string& user) {
		const auto rows = db.query("SELECT role, auth_epoch, mfa_revision FROM users WHERE id = $1", {user});
		const Json claims{{"sub", user}, {"role", *rows.at(0, "role")}, {"authEpoch", std::stoll(*rows.at(0, "auth_epoch"))},
		                  {"mfaRevision", std::stoll(*rows.at(0, "mfa_revision"))}, {"tokenType", "user_access"}};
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

World& world() {
	static World w;
	return w;
}

/** 失敗の "status 文言"。成功なら "ok"。 */
template <class Fn>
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

Reply request(http::verb verb, const std::string& target, const Headers& headers = {}, const std::string& body = {}) {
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

Reply begin_link(const std::string& user, const Json& provider, const std::string& proof = {}) {
	Headers headers{{"Authorization", "Bearer " + world().token_for(user)}, {"Content-Type", "application/json"}};
	if (!proof.empty()) headers.emplace_back("X-Cernere-Action-Proof", proof);
	return request(http::verb::post, "/api/auth/link", headers, lapilli::json::stringify(Json{{"provider", provider}}));
}

struct Started {
	std::string state, cookie, url;
	[[nodiscard]] std::string param(const char* name) const {
		return lapilli::url::query_get(lapilli::url::parse_query(lapilli::url::parse(url)->search), name).value_or("");
	}
};

Started start_link(const std::string& user, const std::string& provider) {
	world().redis.command({"DEL", "ratelimit:oauth-link:" + user});
	const auto r = begin_link(user, provider);
	LAPILLI_CHECK_EQ(r.status, 200);
	Started out{{}, r.cookie.substr(0, r.cookie.find(';')), r.body.at("authorizationUrl").get<std::string>()};
	out.state = out.param("state");
	return out;
}

Reply callback(const std::string& provider, const std::string& state, const std::string& cookie, const std::string& code = "code-1") {
	std::string target = "/auth/" + provider + "/callback?state=" + lapilli::url::encode_uri_component(state);
	if (!code.empty()) target += "&code=" + code;
	return request(http::verb::get, target, cookie.empty() ? Headers{} : Headers{{"Cookie", "a=1; " + cookie}});
}

/** 失敗の redirect の案内。 */
std::string message_of(const Reply& r) {
	LAPILLI_CHECK_EQ(r.status, 302);
	const auto url = lapilli::url::parse(r.location);
	const auto query = lapilli::url::parse_query(url->search);
	const auto error = lapilli::url::query_get(query, "authError");
	return error ? *error : lapilli::url::query_get(query, "error").value_or("(none) " + r.location);
}

void github_profile(const Json& patch = Json::object()) {
	Json user{{"id", 4242}, {"login", "octo"}, {"name", nullptr}, {"avatar_url", "https://a.example/x"}, {"email", nullptr}};
	user.update(patch);
	world().network.on(github_token, 200, Json{{"access_token", "gho_x"}});
	world().network.on(github_user, 200, user);
}

// ── edge ──

Json binding_input(const Json& patch = Json::object()) {
	Json p{{"projectKey", hub}, {"teamDomain", team}, {"audTags", Json::array({"aud-1"})}, {"allowedEmailDomains", Json::array({"example.co.jp"})},
	       {"provisioning", "auto"}, {"subjectClaim", "sub"}};
	p.update(patch);
	return p;
}

/** hub の binding を置き直す。 */
void set_binding(const Json& patch = Json::object()) {
	auto& w = world();
	w.db.query("DELETE FROM edge_idp_bindings");
	w.command(admin, "edge_idp", "register", binding_input(patch), hub);
	w.network.clear();
	w.network.on(cf_certs, 200, w.jwks());
}

Json assertion_claims(const std::string& email, const std::string& subject, const Json& patch = Json::object()) {
	Json claims{{"iss", "https://" + team}, {"aud", Json::array({"aud-1"})}, {"sub", "cf-" + email}, {"email", email},
	            {"identity_nonce", app::random_uuid()}, {"custom", Json::object()}};
	if (!subject.empty()) claims["custom"]["sub"] = subject;
	claims.update(patch);
	return claims;
}

Json edge_login(const Json& claims, const Json& patch = Json::object(), const std::string& project = hub) {
	auto& w = world();
	Json payload{{"assertion", w.sign(claims)}, {"client_id", "hub-client"}, {"target", hub_origin}, {"code_challenge", s256(verifier)}};
	payload.update(patch);
	app::ProjectCommandContext ctx{project, w.db, w.config, w.projects, w.redis, {}, &w.external};
	return w.project_dispatcher.dispatch(ctx, "auth", "edge_assertion", payload);
}
std::string edge_refusal(const Json& claims, const Json& patch = Json::object()) {
	return refusal([&] { edge_login(claims, patch); });
}

std::string user_by_email(const std::string& email) {
	const auto rows = world().db.query("SELECT id FROM users WHERE lower(email) = $1", {email});
	return rows.empty() ? "" : *rows.rows[0][0];
}

/** 許可待ちを通し、同意を不要にする。 */
void admit(const std::string& email) { world().db.query("UPDATE users SET access_status = 'active' WHERE lower(email) = $1", {email}); }

} // namespace

LAPILLI_TEST("連携の開始は Node 版と同じ URL を返し、state を browser に結び付ける") {
	auto& w = world();
	const auto& sample = test::external_data().at("link");
	for (const std::string provider : {"github", "google", "discord"}) {
		const auto r = begin_link(alice, provider);
		LAPILLI_CHECK_EQ(r.status, 200);
		const auto url = lapilli::url::parse(r.body.at("authorizationUrl").get<std::string>());
		const auto want = lapilli::url::parse(sample.at("urls").at(provider).get<std::string>());
		LAPILLI_CHECK_EQ(url->origin() + url->pathname, want->origin() + want->pathname);
		auto got = lapilli::url::parse_query(url->search);
		const std::string state = lapilli::url::query_get(got, "state").value_or("");
		// 乱数の値だけを Node 版の値に置き換えて、並びまで比べる。
		if (provider == "google") {
			const auto record = lapilli::json::parse(*w.redis.get("googleoidc:" + lapilli::crypto::sha256_hex(state)));
			LAPILLI_CHECK_EQ(record.at("nonce").get<std::string>(), *lapilli::url::query_get(got, "nonce"));
			LAPILLI_CHECK_EQ(s256(record.at("codeVerifier").get<std::string>()), *lapilli::url::query_get(got, "code_challenge"));
			LAPILLI_CHECK_EQ(record.size(), std::size_t{4});
		}
		for (auto& [name, value] : got) {
			if (name == "state") value = sample.at("state").get<std::string>();
			if (name == "nonce") value = sample.at("nonce").get<std::string>();
			if (name == "code_challenge") value = s256(sample.at("codeVerifier").get<std::string>());
		}
		LAPILLI_CHECK_EQ("?" + lapilli::url::serialize_query(got), want->search);

		LAPILLI_CHECK(state.starts_with("link:") && app::is_uuid(state.substr(5)));
		LAPILLI_CHECK_EQ(r.cookie, "cernere_csrf_state=link%3A" + state.substr(5) + "; Path=/; Max-Age=600; SameSite=Lax; HttpOnly; Secure");
		const auto grant = lapilli::json::parse(*w.redis.get("oauthlink:" + state));
		LAPILLI_CHECK(grant.at("userId") == alice && grant.at("provider") == provider);
		const auto ttl = w.redis.command({"TTL", "oauthlink:" + state}).integer;
		LAPILLI_CHECK(ttl > 590 && ttl <= 600);
	}
}

LAPILLI_TEST("Google の設定の誤りは Node 版と同じ文言で断る") {
	auto& w = world();
	for (const auto& sample : test::external_data().at("link").at("googleConfigs")) {
		app::Config config = w.config;
		const auto& patch = sample.at("patch");
		config.google_hosted_domains = patch.value("googleOidcHostedDomains", std::string());
		config.google.redirect_uri = patch.value("googleRedirectUri", config.google.redirect_uri);
		config.google.client_id = patch.value("googleClientId", config.google.client_id);
		std::string url;
		const auto refused = refusal([&] { url = app::google::start(w.redis, config, "link:x"); });
		if (sample.contains("error")) {
			LAPILLI_CHECK_EQ(refused, std::to_string(sample.at("status").get<int>()) + " " + sample.at("error").get<std::string>());
		} else {
			LAPILLI_CHECK_EQ(refused, std::string("ok"));
			const auto hd = [](const std::string& text) { return text.find("&hd=") == std::string::npos ? "" : text.substr(text.find("&hd=")); };
			LAPILLI_CHECK_EQ(hd(url), hd(sample.at("value").get<std::string>()));
		}
	}
}

LAPILLI_TEST("連携の開始には認証と、パスキーのある人は操作ごとの確認が要る") {
	auto& w = world();
	LAPILLI_CHECK_EQ(request(http::verb::post, "/api/auth/link", {}, R"({"provider":"github"})").status, 401);
	LAPILLI_CHECK_EQ(begin_link(alice, "gitlab").error(), std::string("Unsupported OAuth provider"));
	LAPILLI_CHECK_EQ(begin_link(alice, nullptr).status, 400);
	LAPILLI_CHECK_EQ(begin_link(carol, "github").error(), std::string("Action authentication required"));
	const auto proof = [&](const std::string& action, const std::string& resource) {
		const auto token = w.token_for(carol);
		const auto made = app::issue_action_proof(w.redis, {carol, app::http_action_binding(token), action, resource}).at("proof").get<std::string>();
		return request(http::verb::post, "/api/auth/link",
		               {{"Authorization", "Bearer " + token}, {"Content-Type", "application/json"}, {"X-Cernere-Action-Proof", made}}, R"({"provider":"github"})");
	};
	LAPILLI_CHECK_EQ(proof("oauth.link", "google").status, 403);
	LAPILLI_CHECK_EQ(proof("oauth.unlink", "github").status, 403);
	LAPILLI_CHECK_EQ(proof("oauth.link", "github").status, 200);
	// 1 分に 20 回まで。
	int last = 0;
	for (int i = 0; i < 21; ++i) last = begin_link(bob, "github").status;
	LAPILLI_CHECK_EQ(last, 429);
}

LAPILLI_TEST("GitHub の callback は確かめた本人だけを連携し、二度は使えない") {
	auto& w = world();
	w.network.clear();
	github_profile();
	const auto link = start_link(alice, "github");
	const auto r = callback("github", link.state, link.cookie);
	LAPILLI_CHECK_EQ(r.location, frontend + "?linked=github");
	LAPILLI_CHECK_EQ(r.cookie, std::string("cernere_csrf_state=; Path=/; Max-Age=0"));
	LAPILLI_CHECK_EQ(w.column(alice, "github_id"), std::string("4242"));
	const auto sent = w.network.sent();
	LAPILLI_CHECK_EQ(sent.size(), std::size_t{2});
	LAPILLI_CHECK(lapilli::json::parse(sent[0].body) == Json({{"client_id", "gh id"}, {"client_secret", "s"}, {"code", "code-1"}, {"redirect_uri", w.config.github.redirect_uri}}));
	LAPILLI_CHECK_EQ(callback("github", link.state, link.cookie).location.find("authError=Account%20link%20expired") != std::string::npos, true);
	LAPILLI_CHECK_EQ(w.network.sent().size(), std::size_t{2});

	// 同じ GitHub を別の人が連携しようとした。
	const auto second = start_link(bob, "github");
	LAPILLI_CHECK_EQ(message_of(callback("github", second.state, second.cookie)), std::string("This GitHub account is already linked to another user"));
	LAPILLI_CHECK_EQ(w.column(bob, "github_id"), std::string());
}

LAPILLI_TEST("state が cookie と違う・別の事業者・期限切れの callback は連携しない") {
	auto& w = world();
	w.network.clear();
	github_profile(Json{{"id", 5151}});
	const auto link = start_link(bob, "github");
	const auto other = start_link(alice, "github");
	LAPILLI_CHECK_EQ(message_of(callback("github", link.state, "")), std::string("Invalid OAuth state"));
	LAPILLI_CHECK_EQ(message_of(callback("github", link.state, other.cookie)), std::string("Invalid OAuth state"));
	LAPILLI_CHECK_EQ(message_of(callback("github", link.state, "cernere_csrf_state=%E0%A4%A")), std::string("Invalid OAuth state"));
	LAPILLI_CHECK_EQ(message_of(callback("github", link.state, link.cookie, "")), std::string("Authorization code not provided"));
	LAPILLI_CHECK_EQ(message_of(callback("discord", link.state, link.cookie)), std::string("Account link expired; please start linking again"));
	LAPILLI_CHECK_EQ(message_of(callback("github", "plain", "cernere_csrf_state=plain")), std::string("This sign-in method has been retired. Sign in with a passkey."));
	LAPILLI_CHECK_EQ(message_of(callback("discord", "plain", "cernere_csrf_state=plain")), std::string("Discord sign-in is not supported; start from account linking"));
	for (const auto& bad : {std::string("null"), std::string("\"") + bob + "\"", std::string(R"({"userId":"x","provider":"github"})")}) {
		w.redis.set_ex("oauthlink:link:bad", bad, 60);
		LAPILLI_CHECK_EQ(message_of(callback("github", "link:bad", "cernere_csrf_state=link%3Abad")), std::string("Account link expired; please start linking again"));
	}
	LAPILLI_CHECK(w.network.sent().empty());
	// ここまでの失敗は記録を使っていないので、正しい callback はまだ通る。
	LAPILLI_CHECK_EQ(callback("github", link.state, link.cookie).location, frontend + "?linked=github");

	// Node 版が置いた記録 (authEpoch なし) も使える。始めたあとに全端末を無効にした人には書かない。
	w.redis.set_ex("oauthlink:link:node", lapilli::json::stringify(Json{{"userId", bob}, {"provider", "github"}}), 60);
	LAPILLI_CHECK_EQ(callback("github", "link:node", "cernere_csrf_state=link%3Anode").location, frontend + "?linked=github");
	const auto stale = start_link(alice, "github");
	w.db.query("UPDATE users SET auth_epoch = auth_epoch + 1 WHERE id = $1", {alice});
	github_profile(Json{{"id", 6161}});
	LAPILLI_CHECK_EQ(message_of(callback("github", stale.state, stale.cookie)), std::string("Account link expired; please start linking again"));
	LAPILLI_CHECK_EQ(w.column(alice, "github_id"), std::string("4242"));
	const auto locked = start_link(alice, "github");
	w.db.query("UPDATE users SET access_status = 'locked' WHERE id = $1", {alice});
	LAPILLI_CHECK_EQ(message_of(callback("github", locked.state, locked.cookie)), std::string("Account link expired; please start linking again"));
	w.db.query("UPDATE users SET access_status = 'active' WHERE id = $1", {alice});
}

LAPILLI_TEST("事業者の失敗は決まった案内だけを返す") {
	auto& w = world();
	const auto attempt = [&](const std::string& provider) {
		const auto link = start_link(bob, provider);
		return message_of(callback(provider, link.state, link.cookie));
	};
	w.network.clear();
	LAPILLI_CHECK_EQ(attempt("github"), std::string("Failed to exchange GitHub authorization code"));
	w.network.on(github_token, 200, Json{{"error", "bad_verification_code"}});
	LAPILLI_CHECK_EQ(attempt("github"), std::string("GitHub did not return an access token"));
	w.network.on(github_token, 200, Json{{"access_token", "x\r\nInjected: 1"}});
	LAPILLI_CHECK_EQ(attempt("github"), std::string("GitHub did not return an access token"));
	w.network.on(github_token, 200, Json{{"access_token", "gho_x"}});
	LAPILLI_CHECK_EQ(attempt("github"), std::string("Failed to fetch GitHub profile"));
	for (const auto& patch : {Json{{"id", "4242"}}, Json{{"id", 1.5}}, Json{{"login", ""}}, Json{{"name", 1}}, Json{{"avatar_url", nullptr}}}) {
		github_profile(patch);
		LAPILLI_CHECK_EQ(attempt("github"), std::string("GitHub returned an invalid user profile"));
	}
	LAPILLI_CHECK_EQ(attempt("discord"), std::string("Failed to exchange Discord authorization code"));
	w.network.on(discord_token, 200, Json{{"access_token", "d"}});
	LAPILLI_CHECK_EQ(attempt("discord"), std::string("Failed to fetch Discord profile"));
	w.network.on(discord_user, 200, Json{{"id", "9"}, {"username", ""}});
	LAPILLI_CHECK_EQ(attempt("discord"), std::string("Discord returned an invalid user profile"));
	LAPILLI_CHECK_EQ(attempt("google"), std::string("Google authorization code could not be exchanged; start again"));
	w.network.on(google_token, 200, Json{{"access_token", "x"}});
	LAPILLI_CHECK_EQ(attempt("google"), std::string("Google did not return an ID token"));
}

LAPILLI_TEST("Discord の連携は表示名を保存する") {
	auto& w = world();
	w.network.clear();
	w.network.on(discord_token, 200, Json{{"access_token", "d"}});
	w.network.on(discord_user, 200, Json{{"id", "900"}, {"username", "ada_l"}, {"global_name", " Ada "}});
	const auto link = start_link(alice, "discord");
	LAPILLI_CHECK_EQ(callback("discord", link.state, link.cookie).location, frontend + "?linked=discord");
	LAPILLI_CHECK_EQ(w.column(alice, "discord_id") + "/" + w.column(alice, "discord_username"), std::string("900/Ada"));
	const auto form = lapilli::url::parse_query(w.network.sent().front().body);
	LAPILLI_CHECK_EQ(lapilli::url::query_get(form, "grant_type").value_or(""), std::string("authorization_code"));
	const auto second = start_link(bob, "discord");
	LAPILLI_CHECK_EQ(callback("discord", second.state, second.cookie).location, frontend + "?linkError=discord_already_linked");
	w.network.on(discord_user, 200, Json{{"id", "901"}, {"username", "bob_l"}, {"global_name", nullptr}});
	const auto third = start_link(bob, "discord");
	callback("discord", third.state, third.cookie);
	LAPILLI_CHECK_EQ(w.column(bob, "discord_username"), std::string("bob_l"));
}

LAPILLI_TEST("Google の連携は ID token を確かめ、検証済みのメールを保存する") {
	auto& w = world();
	w.network.clear();
	w.network.on(google_certs, [body = lapilli::json::stringify(w.jwks())](const app::OutboundRequest&) {
		return app::OutboundResponse{200, {{"Cache-Control", "public, max-age=3600"}}, body};
	});
	const auto answer = [&](const Started& link, const Json& patch = Json::object()) {
		Json claims{{"iss", "https://accounts.google.com"}, {"aud", "goog"}, {"sub", "g-100"}, {"email", "alice@example.com"}, {"email_verified", true},
		            {"nonce", link.param("nonce")}};
		claims.update(patch);
		w.network.on(google_token, 200, Json{{"id_token", w.sign(claims)}});
	};
	const auto link = start_link(alice, "google");
	answer(link);
	LAPILLI_CHECK_EQ(callback("google", link.state, link.cookie).location, frontend + "?linked=google");
	LAPILLI_CHECK_EQ(w.column(alice, "google_id") + "/" + w.column(alice, "google_verified_email"), std::string("g-100/alice@example.com"));
	// PKCE の verifier が、開始の challenge と対になっている。
	const auto form = lapilli::url::parse_query(w.network.sent().front().body);
	LAPILLI_CHECK_EQ(s256(lapilli::url::query_get(form, "code_verifier").value_or("")), link.param("code_challenge"));

	const auto again = callback("google", link.state, link.cookie);
	LAPILLI_CHECK(again.location.starts_with(frontend + "/login/google/callback?error="));
	LAPILLI_CHECK_EQ(again.cookie, std::string("cernere_csrf_state=; Path=/; Max-Age=0"));
	LAPILLI_CHECK_EQ(message_of(again), std::string("Google sign-in expired or already used; start again"));

	const auto replayed = start_link(bob, "google");
	answer(replayed, Json{{"nonce", link.param("nonce")}, {"sub", "g-200"}});
	LAPILLI_CHECK_EQ(message_of(callback("google", replayed.state, replayed.cookie)), std::string("Google identity could not be verified"));
	const auto taken = start_link(bob, "google");
	answer(taken);
	LAPILLI_CHECK_EQ(message_of(callback("google", taken.state, taken.cookie)), std::string("This Google account is already linked to another user"));
	LAPILLI_CHECK_EQ(w.column(bob, "google_id"), std::string());
	// Google の画面には、本人確認の部品が書いた文言だけを出す。
	LAPILLI_CHECK_EQ(message_of(callback("google", "x", "")), std::string("Google sign-in failed; please start again"));
	const auto expired = start_link(bob, "google");
	answer(expired);
	w.redis.del({"oauthlink:" + expired.state});
	LAPILLI_CHECK_EQ(message_of(callback("google", expired.state, expired.cookie)), std::string("Google sign-in failed; please start again"));
}

LAPILLI_TEST("GitHub / Google のログインの入口は廃止の案内だけを返す") {
	const std::string retired = "This sign-in method has been retired. Sign in with a passkey.";
	LAPILLI_CHECK_EQ(message_of(request(http::verb::get, "/auth/github/login")), retired);
	const auto google = request(http::verb::get, "/auth/google/login");
	LAPILLI_CHECK(google.location.starts_with(frontend + "/login/google/callback?error="));
	LAPILLI_CHECK_EQ(message_of(google), retired);
	LAPILLI_CHECK_EQ(request(http::verb::get, "/auth/discord/login").status, 404);
	LAPILLI_CHECK_EQ(request(http::verb::get, "/auth/gitlab/callback").status, 404);
	LAPILLI_CHECK_EQ(request(http::verb::post, "/auth/github/callback").status, 404);
}

LAPILLI_TEST("edge_idp の登録の検査と保存は Node 版と同じ") {
	auto& w = world();
	for (const auto& sample : test::external_data().at("inputs")) {
		w.db.query("DELETE FROM edge_idp_bindings");
		const auto& payload = sample.at("payload");
		const bool keyed = payload.contains("projectKey") && payload.at("projectKey").is_string();
		if (!keyed) continue; // 確認 (proof) の対象が決まらないので、入力の検査より先に断る
		Json made;
		const auto refused = refusal([&] { made = w.command(admin, "edge_idp", "register", payload,
		                                                      lapilli::text::js_trim(payload.at("projectKey").get<std::string>())); });
		if (sample.contains("error")) {
			LAPILLI_CHECK_EQ(refused, "400 " + sample.at("error").get<std::string>());
			continue;
		}
		LAPILLI_CHECK_EQ(refused, std::string("ok"));
		for (const auto& [key, value] : sample.at("value").items()) LAPILLI_CHECK(made.at(key) == value);
		LAPILLI_CHECK(made.at("isActive") == true && made.at("provider") == "cf_access");
	}
}

LAPILLI_TEST("edge_idp は管理者だけが、操作ごとの確認を付けて変えられる") {
	auto& w = world();
	set_binding();
	LAPILLI_CHECK_EQ(refusal([&] { w.command(alice, "edge_idp", "list", Json::object()); }), std::string("403 System admin required"));
	LAPILLI_CHECK_EQ(refusal([&] { w.command(admin, "edge_idp", "disable", Json{{"projectKey", hub}}); }).substr(0, 4), std::string("403 "));
	LAPILLI_CHECK_EQ(refusal([&] { w.command(admin, "edge_idp", "nope", Json::object()); }), std::string("400 Unknown edge_idp action: nope"));
	LAPILLI_CHECK_EQ(refusal([&] { w.command(admin, "edge_idp", "register", binding_input(), hub); }),
	                 "409 binding already exists for project " + hub);
	const auto updated = w.command(admin, "edge_idp", "update", Json{{"projectKey", hub}, {"provisioning", "link_only"}, {"subjectClaim", nullptr}}, hub);
	LAPILLI_CHECK(updated.at("provisioning") == "link_only" && updated.at("subjectClaim").is_null() && updated.at("audTags") == Json::array({"aud-1"}));
	LAPILLI_CHECK_EQ(refusal([&] { w.command(admin, "edge_idp", "update", Json{{"projectKey", hub}, {"teamDomain", "evil.example"}}, hub); }),
	                 std::string("400 teamDomain must be <team>.cloudflareaccess.com"));
	LAPILLI_CHECK_EQ(refusal([&] { w.command(admin, "edge_idp", "enable", Json{{"projectKey", "missing"}}, "missing"); }),
	                 std::string("404 binding not found for project missing"));
	LAPILLI_CHECK(w.command(admin, "edge_idp", "disable", Json{{"projectKey", hub}}, hub).at("isActive") == false);
	LAPILLI_CHECK_EQ(edge_refusal(assertion_claims("a@example.co.jp", "s")), std::string("401 edge_assertion_rejected: no_binding"));
	LAPILLI_CHECK(w.command(admin, "edge_idp", "enable", Json{{"projectKey", hub}}, hub).at("isActive") == true);
	LAPILLI_CHECK_EQ(w.command(admin, "edge_idp", "list", Json::object()).size(), std::size_t{1});
}

LAPILLI_TEST("assertion で初めて来た人は許可待ちになり、許可と同意のあとに authCode を受け取る") {
	auto& w = world();
	set_binding();
	w.network.on(cf_identity, 200, Json{{"email", "Taro@example.co.jp"}, {"name", "山田 太郎"}, {"user_uuid", "u-1"}, {"idp", Json{{"type", "google"}}},
	                                    {"groups", Json::array({Json{{"id", "g1"}, {"name", "Dev"}}})}});
	const auto claims = assertion_claims("Taro@example.co.jp", "sub-taro");
	const Json with_cookie{{"cfAuthorization", "cookie-1"}, {"returnTo", hub_origin + "/after?x=1#frag"}};
	// 登録の許可が下りるまでは authCode を出さない。理由の中身はサービスへ返さない。
	LAPILLI_CHECK_EQ(edge_refusal(claims, with_cookie), std::string("401 edge_assertion_rejected: internal"));
	const auto user = user_by_email("taro@example.co.jp");
	LAPILLI_CHECK_EQ(w.column(user, "login") + "/" + w.column(user, "display_name") + "/" + w.column(user, "display_name_source") + "/" + w.column(user, "access_status"),
	                 std::string("taro/山田 太郎/idp/pending"));
	admit("taro@example.co.jp");

	const auto blocked = edge_login(claims, with_cookie);
	LAPILLI_CHECK(blocked.at("consentRequired") == true);
	const auto consent = blocked.at("consentUrl").get<std::string>();
	LAPILLI_CHECK(consent.starts_with(frontend + "/consent?ticket="));
	const auto ticket = consent.substr(consent.find('=') + 1);
	const auto decided = request(http::verb::post, "/api/consent/decide", {{"Authorization", "Bearer " + w.token_for(user)}, {"Content-Type", "application/json"}},
	                             lapilli::json::stringify(Json{{"ticket", ticket}, {"decision", "grant"}, {"recommended", Json::array({"profile.read:bio"})}}));
	// 同意の画面へは authCode を渡さず、戻す先だけを渡す。
	LAPILLI_CHECK_EQ(decided.status, 200);
	LAPILLI_CHECK_EQ(lapilli::json::stringify(decided.body), R"({"kind":"redirect","url":")" + hub_origin + R"(/after?x=1"})");

	const auto done = edge_login(claims, with_cookie);
	LAPILLI_CHECK(done.at("groups") == Json::array({Json{{"id", "g1"}, {"name", "Dev"}}}));
	const auto code = app::consume_auth_code(w.redis, done.at("authCode").get<std::string>(), {"service", hub, "", verifier});
	LAPILLI_CHECK(code && code->at("subject").at("sub") == user && !code->at("subject").contains("authentication"));
	LAPILLI_CHECK_EQ(w.db.query("SELECT 1 FROM project_data_corp_hub WHERE user_id = $1", {user}).size(), std::size_t{1});
	LAPILLI_CHECK(!w.column(user, "last_login_at").empty());
	// 同じ identity_nonce の間は、問い合わせ直さない。鍵も取り直さない。
	LAPILLI_CHECK_EQ(w.network.count(cf_identity), std::size_t{1});
	LAPILLI_CHECK_EQ(w.db.query("SELECT 1 FROM users WHERE lower(email) = 'taro@example.co.jp'").size(), std::size_t{1});
}

LAPILLI_TEST("戻す先は登録した origin の内側だけ") {
	auto& w = world();
	set_binding();
	w.db.query("INSERT INTO users (id, login, display_name, email, role, access_status) VALUES (gen_random_uuid(), 'ret', 'ret', 'ret@example.co.jp', 'general', 'active')");
	const auto destination = [&](const Json& patch) {
		const auto url = edge_login(assertion_claims("ret@example.co.jp", ""), patch).at("consentUrl").get<std::string>();
		const auto record = lapilli::json::parse(*w.redis.get("consent-ticket:" + s256(url.substr(url.find('=') + 1))));
		LAPILLI_CHECK(record.at("deliverAuthCode") == false && record.at("channel") == "service");
		return lapilli::json::stringify(record.at("continuation"));
	};
	LAPILLI_CHECK_EQ(destination(Json::object()), R"({"kind":"redirect","url":")" + hub_origin + R"(/"})");
	LAPILLI_CHECK_EQ(destination(Json{{"returnTo", "https://evil.example/x"}}), std::string("null"));
	LAPILLI_CHECK_EQ(destination(Json{{"returnTo", "https://u@hub.example.test/x"}}), std::string("null"));
	LAPILLI_CHECK_EQ(destination(Json{{"returnTo", "javascript:alert(1)"}}), std::string("null"));
}

LAPILLI_TEST("認可の宛先と PKCE は assertion を見る前に確かめる") {
	set_binding();
	const auto claims = assertion_claims("x@example.co.jp", "");
	LAPILLI_CHECK_EQ(edge_refusal(claims, Json{{"assertion", ""}}), std::string("400 Missing or invalid field: assertion"));
	LAPILLI_CHECK_EQ(edge_refusal(claims, Json{{"code_challenge", "x"}}), std::string("400 S256 code_challenge is required"));
	LAPILLI_CHECK_EQ(edge_refusal(claims, Json{{"target", ""}}), std::string("400 client_id and target are required"));
	LAPILLI_CHECK_EQ(edge_refusal(claims, Json{{"target", "https://evil.example"}}), std::string("401 Invalid Composite destination"));
	LAPILLI_CHECK_EQ(edge_refusal(claims, Json{{"client_id", "other-client"}}), std::string("401 Invalid Composite destination"));
	LAPILLI_CHECK_EQ(edge_refusal(claims, Json{{"code_audience", "kiosk"}}), std::string("400 Invalid authorization code audience"));
	LAPILLI_CHECK(world().network.sent().empty());
	LAPILLI_CHECK_EQ(user_by_email("x@example.co.jp"), std::string());
}

LAPILLI_TEST("利用者の解決: 作り方の設定・メールの大文字・subject とメールの追従") {
	auto& w = world();
	w.db.query("INSERT INTO users (id, login, display_name, email, role, access_status) VALUES ('11111111-0000-4000-8000-000000000001', 'Hana', '花', 'Hana@Example.co.jp', 'general', 'active')");
	const std::string hana = "11111111-0000-4000-8000-000000000001";
	set_binding(Json{{"provisioning", "invite_only"}});
	LAPILLI_CHECK_EQ(edge_refusal(assertion_claims("hana@example.co.jp", "sub-hana")), std::string("401 edge_assertion_rejected: not_provisioned"));
	set_binding(Json{{"provisioning", "link_only"}});
	LAPILLI_CHECK_EQ(edge_refusal(assertion_claims("new@example.co.jp", "sub-new")), std::string("401 edge_assertion_rejected: not_provisioned"));
	LAPILLI_CHECK_EQ(user_by_email("new@example.co.jp"), std::string());
	// 本人が決めた名前は、IdP の名前で上書きしない。
	Json claims = assertion_claims("hana@example.co.jp", "sub-hana");
	claims["custom"]["name"] = "IdP の名前";
	LAPILLI_CHECK(edge_login(claims).at("consentRequired") == true);
	LAPILLI_CHECK_EQ(w.column(hana, "display_name"), std::string("花"));

	// subject が同じなら、メールの変更に追従する。
	LAPILLI_CHECK(edge_login(assertion_claims("hanako@example.co.jp", "sub-hana")).at("consentRequired") == true);
	LAPILLI_CHECK_EQ(w.column(hana, "email"), std::string("hanako@example.co.jp"));
	// subject が変わっていても、メールが同じなら同じ人。
	LAPILLI_CHECK(edge_login(assertion_claims("hanako@example.co.jp", "sub-hana-2")).at("consentRequired") == true);
	auto rows = w.db.query("SELECT idp_subject, email FROM edge_identities WHERE user_id = $1", {hana});
	LAPILLI_CHECK(rows.size() == 1 && rows.at(0, "idp_subject") == "sub-hana-2" && rows.at(0, "email") == "hanako@example.co.jp");
	// 新しいメールが別の人のものなら、何も変えずに断る。
	w.db.query("INSERT INTO users (id, login, display_name, email, role, access_status) VALUES (gen_random_uuid(), 'taken', 't', 'Taken@example.co.jp', 'general', 'active')");
	LAPILLI_CHECK_EQ(edge_refusal(assertion_claims("taken@example.co.jp", "sub-hana-2")), std::string("401 edge_assertion_rejected: email_conflict"));
	LAPILLI_CHECK_EQ(w.column(hana, "email"), std::string("hanako@example.co.jp"));

	// 名前が埋まっていれば番号を付け、使えない文字は落とす。
	set_binding();
	edge_refusal(assertion_claims("ta+ken@example.co.jp", ""));
	LAPILLI_CHECK_EQ(w.column(user_by_email("ta+ken@example.co.jp"), "login") + "/" + w.column(user_by_email("ta+ken@example.co.jp"), "display_name"),
	                 std::string("taken1/ta+ken"));
}

LAPILLI_TEST("同じ人の初回が同時に届いても、アカウントは 1 つ") {
	auto& w = world();
	set_binding();
	std::vector<std::future<std::string>> runs;
	for (int i = 0; i < 6; ++i) runs.push_back(std::async(std::launch::async, [] { return edge_refusal(assertion_claims("both@example.co.jp", "sub-both")); }));
	for (auto& run : runs) LAPILLI_CHECK_EQ(run.get(), std::string("401 edge_assertion_rejected: internal")); // 許可待ち
	LAPILLI_CHECK_EQ(w.db.query("SELECT 1 FROM users WHERE email = 'both@example.co.jp'").size(), std::size_t{1});
	LAPILLI_CHECK_EQ(w.db.query("SELECT 1 FROM edge_identities WHERE email = 'both@example.co.jp'").size(), std::size_t{1});
}

LAPILLI_TEST("判定できない・まだ作っていない確認・企業接続の project は通さない") {
	auto& w = world();
	set_binding();
	w.network.on(cf_identity, 200, Json{{"email", "someone@example.co.jp"}});
	LAPILLI_CHECK_EQ(edge_refusal(assertion_claims("mix@example.co.jp", ""), Json{{"cfAuthorization", "c"}}), std::string("401 edge_assertion_rejected: identity_mismatch"));
	LAPILLI_CHECK_EQ(user_by_email("mix@example.co.jp"), std::string());
	set_binding(Json{{"requireDeviceCheck", true}});
	LAPILLI_CHECK_EQ(edge_refusal(assertion_claims("mix@example.co.jp", "")), std::string("401 edge_assertion_rejected: device_check_required"));
	set_binding();
	w.db.query("UPDATE edge_idp_bindings SET admin_groups = '[\"ops\"]'");
	LAPILLI_CHECK_EQ(edge_refusal(assertion_claims("mix@example.co.jp", "")), std::string("401 edge_assertion_rejected: role_mapping_unsupported"));
	set_binding();
	LAPILLI_CHECK_EQ(edge_refusal(assertion_claims("mix@evil.example", "")), std::string("401 edge_assertion_rejected: domain"));
	// 1 人 5 分に 30 回まで。
	std::string last;
	for (int i = 0; i < 31; ++i) last = edge_refusal(assertion_claims("many@example.co.jp", ""));
	LAPILLI_CHECK_EQ(last, std::string("401 edge_assertion_rejected: rate_limited"));

	const std::string org = "0f0f0f0f-0000-4000-8000-000000000009";
	w.db.query("INSERT INTO organizations (id, name, slug, created_by) VALUES ($1, 'Org', 'org', $2)", {org, admin});
	w.db.query("INSERT INTO oidc_clients (client_id, client_secret_hash, name, redirect_uris) VALUES ('oidc-hub', 'x', 'Hub', '[]'::jsonb)");
	w.db.query("INSERT INTO enterprise_connections (project_key, organization_id, oidc_client_id, team_domain, audience, require_mfa, max_authentication_age, "
	           "max_session_seconds, is_active, revision) VALUES ($1, $2, 'oidc-hub', $3, repeat('a', 64), true, 3600, 3600, false, gen_random_uuid())", {hub, org, team});
	LAPILLI_CHECK_EQ(edge_refusal(assertion_claims("mix@example.co.jp", "")), std::string("403 Use enterprise.login for this application"));
	w.db.query("DELETE FROM enterprise_connections");
}

LAPILLI_TEST("get-identity の応答の読み方・保存の形・cookie の検査は Node 版と同じ") {
	auto& w = world();
	const auto run = [&](const std::optional<std::string>& nonce, const std::string& cookie) {
		return app::edge::fetch_identity(w.external, w.redis, team, nonce, cookie);
	};
	for (const auto& sample : test::external_data().at("identities")) {
		w.network.clear();
		w.network.on(cf_identity, 200, sample.at("raw"));
		w.redis.del({"edge:identity:" + team + ":nonce-1"});
		LAPILLI_CHECK_EQ(lapilli::json::stringify(run("nonce-1", "cookie")), lapilli::json::stringify(sample.at("value")));
		for (const auto& [key, value] : sample.at("stored").items()) LAPILLI_CHECK_EQ(w.redis.get(key).value_or(""), value.get<std::string>());
		LAPILLI_CHECK_EQ(lapilli::json::stringify(run("nonce-1", "cookie")), lapilli::json::stringify(sample.at("value")));
		LAPILLI_CHECK_EQ(w.network.sent().size(), std::size_t{1});
	}
	for (const auto& sample : test::external_data().at("cookies")) {
		w.network.clear();
		w.network.on(cf_identity, 200, Json::object());
		run(std::nullopt, sample.at("value").get<std::string>());
		const auto sent = w.network.sent();
		LAPILLI_CHECK_EQ(sent.empty(), sample.at("sent").is_null());
		if (!sent.empty()) {
			LAPILLI_CHECK_EQ(sent[0].url, sample.at("sent").at(0).get<std::string>());
			LAPILLI_CHECK_EQ(sent[0].headers.back().second, sample.at("sent").at(1).get<std::string>());
		}
	}
	w.network.clear();
	w.network.on(cf_identity, 403, Json::object());
	LAPILLI_CHECK(run("nonce-2", "cookie").is_null() && !w.redis.get("edge:identity:" + team + ":nonce-2"));
}

LAPILLI_TEST("来なくなった人の一覧と、メールを復唱させる削除") {
	auto& w = world();
	const std::string old = "22222222-0000-4000-8000-000000000002";
	w.db.query("INSERT INTO users (id, login, display_name, email, role, access_status) VALUES ($1, 'old', 'Old', 'Old@example.co.jp', 'general', 'active')", {old});
	w.db.query("INSERT INTO edge_identities (id, provider, team_domain, email, user_id, last_seen_at) VALUES (gen_random_uuid(), 'cf_access', $1, 'old@example.co.jp', $2, now() - interval '100 days')",
	           {team, old});
	const auto stale = [&](const Json& p) { return w.command(admin, "edge_idp", "stale_identities", p); };
	auto listed = stale(Json::object());
	LAPILLI_CHECK(listed.at("days") == 90 && listed.at("items").size() == 1);
	LAPILLI_CHECK(listed.at("items").at(0).at("userId") == old && listed.at("items").at(0).at("daysSinceSeen") == 100 && listed.at("items").at(0).at("displayName") == "Old");
	LAPILLI_CHECK(stale(Json{{"days", 101}}).at("items").empty());
	for (const auto& days : {Json(0), Json(1.5), Json(3651), Json(nullptr), Json("90")}) {
		LAPILLI_CHECK_EQ(refusal([&] { stale(Json{{"days", days}}); }), std::string("400 days must be an integer between 1 and 3650"));
	}
	const auto purge = [&](const std::string& user, const std::string& email) {
		return refusal([&] { w.command(admin, "edge_idp", "purge_user", Json{{"userId", user}, {"confirmEmail", email}}, user); });
	};
	LAPILLI_CHECK_EQ(refusal([&] { w.command(admin, "edge_idp", "purge_user", Json{{"userId", old}, {"confirmEmail", "old@example.co.jp"}}); }).substr(0, 4), std::string("403 "));
	LAPILLI_CHECK_EQ(purge(old, "other@example.co.jp"), std::string("400 confirmEmail does not match the target user"));
	LAPILLI_CHECK_EQ(purge("33333333-0000-4000-8000-000000000003", "x@example.co.jp"), std::string("404 User not found"));
	w.db.query("INSERT INTO organizations (id, name, slug, created_by) VALUES ('44444444-0000-4000-8000-000000000004', 'Old', 'old-org', $1)", {old});
	LAPILLI_CHECK_EQ(purge(old, "old@example.co.jp"), std::string("409 owns_organizations: transfer ownership first (44444444-0000-4000-8000-000000000004)"));
	w.db.query("DELETE FROM organizations WHERE slug = 'old-org'");
	LAPILLI_CHECK_EQ(purge(old, " OLD@example.co.jp "), std::string("ok"));
	LAPILLI_CHECK_EQ(w.column(old, "id"), std::string("(gone)"));
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM edge_identities WHERE email = 'old@example.co.jp'").empty());
}

// ── 企業認証 ──

namespace {

const std::string org = "0f0f0f0f-0000-4000-8000-000000000001";
const std::string cf_subject = "55555555-0000-4000-8000-000000000005";
const std::string callback_uri = "https://" + team + "/cdn-cgi/access/callback";

Json settings(const Json& patch = Json::object()) {
	Json p{{"projectKey", hub}, {"organizationId", org}, {"oidcClientId", "sso-client"}, {"teamDomain", team}, {"audience", std::string(64, 'a')}, {"requireMfa", true},
	       {"maxAuthenticationAge", 3600}, {"maxSessionSeconds", 600}, {"isActive", true}, {"expectedRevision", nullptr}};
	p.update(patch);
	return p;
}

Json admin_command(const std::string& action, const Json& payload, const std::string& resource = {}) {
	return world().command(admin, "enterprise", action, payload, resource);
}
std::string admin_refusal(const std::string& action, const Json& payload, const std::string& resource = {}) {
	return refusal([&] { admin_command(action, payload, resource); });
}

/** 組織 (alice が一員)・OIDC client・有効な接続を置き直し、接続の版を返す。 */
std::string connect(const Json& patch = Json::object()) {
	auto& w = world();
	w.db.query("DELETE FROM enterprise_connections");
	w.db.query("DELETE FROM organizations WHERE id = $1", {org});
	w.db.query("DELETE FROM oidc_clients WHERE client_id = 'sso-client'");
	w.db.query("INSERT INTO organizations (id, name, slug, created_by) VALUES ($1, 'Corp', 'corp', $2)", {org, admin});
	w.db.query("INSERT INTO organization_members (organization_id, user_id, role, joined_at) VALUES ($1, $2, 'member', now() - interval '1 day')", {org, alice});
	w.db.query("INSERT INTO oidc_clients (client_id, client_secret_hash, name, redirect_uris) VALUES ('sso-client', 'x', 'SSO', $1::jsonb)",
	           {lapilli::json::stringify(Json::array({callback_uri}))});
	w.redis.command({"DEL", "ratelimit:enterprise-login:" + hub});
	w.network.on(cf_certs, 200, w.jwks());
	return admin_command("save_connection", settings(patch), hub).at("revision").get<std::string>();
}

Json project_command(const std::string& action, const Json& payload, const std::string& project = hub) {
	auto& w = world();
	app::ProjectCommandContext ctx{project, w.db, w.config, w.projects, w.redis, {}, &w.external};
	return w.project_dispatcher.dispatch(ctx, "enterprise", action, payload);
}
std::string project_refusal(const std::string& action, const Json& payload, const std::string& project = hub) {
	return refusal([&] { project_command(action, payload, project); });
}

/** Access が alice のログインを中継した assertion。 */
std::string sso_assertion(const std::string& revision, const Json& patch = Json::object()) {
	auto& w = world();
	Json facts{{"amr", Json::array({"pop", "mfa"})}, {"auth_time", core::now_ms() / 1000 - 5}, {"cr_auth_revision", std::stoll(w.column(alice, "mfa_revision"))},
	           {"cr_user_id", alice}, {"cr_connection_revision", revision}};
	facts.update(patch);
	return w.sign(Json{{"iss", "https://" + team}, {"aud", Json::array({std::string(64, 'a')})}, {"sub", cf_subject}, {"type", "app"}, {"custom", facts}});
}

/** 対応付けまで済ませてログインし、応答を返す。 */
Json sso_login(const std::string& revision) {
	admin_command("save_identity", Json{{"projectKey", hub}, {"userId", alice}, {"cloudflareSubject", cf_subject}, {"isActive", true}}, hub + ":" + alice);
	return project_command("login", Json{{"assertion", sso_assertion(revision)}});
}
Json with_token(const Json& login) { return Json{{"enterpriseToken", login.at("enterpriseToken")}}; }

} // namespace

LAPILLI_TEST("企業接続の入力の検査は Node 版と同じ") {
	connect();
	auto& w = world();
	for (const auto& sample : test::external_data().at("connectionInputs")) {
		const auto& payload = sample.at("payload");
		const auto refused = admin_refusal("save_connection", payload, hub);
		// 登録の無い組織・client なので、形の合うものはその先の 409 / 400 で止まる。
		if (sample.contains("error")) {
			const auto* key = payload.contains("projectKey") ? &payload.at("projectKey") : nullptr;
			if (key == nullptr || *key != hub) continue; // 確認 (proof) の対象が合わないので先に断る
			LAPILLI_CHECK_EQ(refused, "400 " + sample.at("error").get<std::string>());
		} else {
			LAPILLI_CHECK_EQ(refused, std::string("409 Connection changed. Reload before saving."));
		}
	}
	for (const auto& sample : test::external_data().at("identityInputs")) {
		const auto& payload = sample.at("payload");
		if (!payload.contains("projectKey") || !payload.contains("userId")) continue;
		const auto refused = admin_refusal("save_identity", payload, hub + ":" + payload.at("userId").get<std::string>());
		LAPILLI_CHECK_EQ(refused, std::string(sample.at("ok") == true ? "400 Add this user to the organization first" : "400 Select a user and the Cloudflare subject UUID"));
	}
	LAPILLI_CHECK_EQ(w.db.query("SELECT 1 FROM enterprise_connections").size(), std::size_t{1});
}

LAPILLI_TEST("企業接続の保存は管理者・確認・版・登録済みの callback を求める") {
	auto& w = world();
	const auto revision = connect();
	LAPILLI_CHECK_EQ(refusal([&] { w.command(alice, "enterprise", "list", Json::object()); }), std::string("403 System admin required"));
	LAPILLI_CHECK_EQ(admin_refusal("save_connection", settings()).substr(0, 4), std::string("403 "));
	LAPILLI_CHECK_EQ(admin_refusal("nope", Json::object()), std::string("400 Unknown enterprise administration action"));
	LAPILLI_CHECK_EQ(admin_refusal("save_connection", settings(), hub), std::string("409 Connection changed. Reload before saving."));
	const std::string unregistered = "400 Select a registered organization, project, and OIDC client with the exact Cloudflare callback";
	LAPILLI_CHECK_EQ(admin_refusal("save_connection", settings(Json{{"expectedRevision", revision}, {"teamDomain", "other.cloudflareaccess.com"}}), hub), unregistered);
	LAPILLI_CHECK_EQ(admin_refusal("save_connection", settings(Json{{"expectedRevision", revision}, {"organizationId", cf_subject}}), hub), unregistered);
	w.db.query("UPDATE oidc_clients SET is_active = false WHERE client_id = 'sso-client'");
	LAPILLI_CHECK_EQ(admin_refusal("save_connection", settings(Json{{"expectedRevision", revision}}), hub), std::string("400 Activate the project and OIDC client first"));
	w.db.query("UPDATE oidc_clients SET is_active = true WHERE client_id = 'sso-client'");
	const auto saved = admin_command("save_connection", settings(Json{{"expectedRevision", revision}, {"maxSessionSeconds", 120}}), hub);
	LAPILLI_CHECK(saved.at("revision") != revision && saved.at("maxSessionSeconds") == 120 && saved.at("requireMfa") == true && saved.size() == 11);

	const auto listed = admin_command("list", Json::object());
	std::string keys;
	for (const auto& [key, value] : listed.items()) keys += key + " ";
	LAPILLI_CHECK_EQ(keys, std::string("connections identities organizations projects clients members suggestions "));
	LAPILLI_CHECK(listed.at("connections") == Json::array({saved}));
	LAPILLI_CHECK(listed.at("members") == Json::array({Json{{"organizationId", org}, {"userId", alice}, {"name", w.column(alice, "display_name")}, {"role", "member"}}}));
	const Json client{{"clientId", "sso-client"}, {"name", "SSO"}, {"redirectUris", Json::array({callback_uri})}, {"isActive", true}};
	const auto& clients = listed.at("clients");
	LAPILLI_CHECK(std::find(clients.begin(), clients.end(), client) != clients.end());
}

LAPILLI_TEST("team が変わったら、前の対応付けを持ち込まない") {
	auto& w = world();
	const auto revision = connect();
	sso_login(revision);
	w.db.query("INSERT INTO enterprise_identity_suggestions (project_key, subject_hash, user_id) VALUES ($1, repeat('b', 64), $2)", {hub, alice});
	const auto count = [&] { return w.db.query("SELECT 1 FROM enterprise_identities").size() + w.db.query("SELECT 1 FROM enterprise_identity_suggestions").size(); };
	const auto same = admin_command("save_connection", settings(Json{{"expectedRevision", revision}}), hub).at("revision").get<std::string>();
	LAPILLI_CHECK_EQ(count(), std::size_t{2});
	w.db.query("UPDATE oidc_clients SET redirect_uris = '[\"https://new.cloudflareaccess.com/cdn-cgi/access/callback\"]' WHERE client_id = 'sso-client'");
	admin_command("save_connection", settings(Json{{"expectedRevision", same}, {"teamDomain", "new.cloudflareaccess.com"}}), hub);
	LAPILLI_CHECK_EQ(count(), std::size_t{0});
}

LAPILLI_TEST("対応付けの無いログインは提案だけを残し、管理者が確定すると通る") {
	auto& w = world();
	const auto revision = connect();
	const std::string unassigned = "403 Cloudflare identity has not been assigned to an active organization member";
	// 組織の外の人は提案にもしない。
	LAPILLI_CHECK_EQ(project_refusal("login", Json{{"assertion", sso_assertion(revision, Json{{"cr_user_id", bob}})}}), unassigned);
	LAPILLI_CHECK(admin_command("list", Json::object()).at("suggestions").empty());
	LAPILLI_CHECK_EQ(project_refusal("login", Json{{"assertion", sso_assertion(revision)}}), unassigned);
	LAPILLI_CHECK_EQ(project_refusal("login", Json{{"assertion", sso_assertion(revision)}}), unassigned);
	const auto suggestions = admin_command("list", Json::object()).at("suggestions");
	const auto digest = lapilli::crypto::sha256_hex(cf_subject);
	LAPILLI_CHECK(suggestions.size() == 1 && suggestions.at(0).at("userId") == alice && suggestions.at(0).at("subjectHash") == digest);
	const auto accept = [&](const std::string& user, const std::string& hash) {
		return admin_refusal("accept_suggestion", Json{{"projectKey", hub}, {"userId", user}, {"subjectHash", hash}}, "");
	};
	LAPILLI_CHECK_EQ(accept(alice, digest).substr(0, 4), std::string("403 ")); // 確認が要る
	const auto accept_with_proof = [&](const std::string& user, const std::string& hash) {
		const auto proof = app::issue_action_proof(w.redis, {admin, "ws:session-" + admin, "enterprise.save_identity", hub + ":" + user}).at("proof").get<std::string>();
		return refusal([&] { w.dispatcher->dispatch(admin, "session-" + admin, "enterprise", "accept_suggestion", Json{{"projectKey", hub}, {"userId", user}, {"subjectHash", hash}}, proof); });
	};
	LAPILLI_CHECK_EQ(accept_with_proof(bob, digest), std::string("404 This suggestion no longer exists; reload"));
	LAPILLI_CHECK_EQ(accept_with_proof(alice, "x"), std::string("400 Select the suggestion to accept"));
	LAPILLI_CHECK_EQ(accept_with_proof(alice, digest), std::string("ok"));
	LAPILLI_CHECK_EQ(accept_with_proof(alice, digest), std::string("404 This suggestion no longer exists; reload"));
	LAPILLI_CHECK(project_command("login", Json{{"assertion", sso_assertion(revision)}}).at("session").at("userId") == alice);
	// 止めた対応付けのある subject は、提案し直さない。
	LAPILLI_CHECK(admin_command("revoke_user", Json{{"projectKey", hub}, {"userId", alice}}, hub + ":" + alice).at("revoked") == true);
	LAPILLI_CHECK_EQ(project_refusal("login", Json{{"assertion", sso_assertion(revision)}}), unassigned);
	LAPILLI_CHECK(admin_command("list", Json::object()).at("suggestions").empty());
	// 別の人のものになっている subject は割り当てられない。
	w.db.query("INSERT INTO organization_members (organization_id, user_id, role) VALUES ($1, $2, 'member')", {org, bob});
	LAPILLI_CHECK_EQ(admin_refusal("save_identity", Json{{"projectKey", hub}, {"userId", bob}, {"cloudflareSubject", cf_subject}, {"isActive", true}}, hub + ":" + bob),
	                 std::string("409 Cloudflare subject is already assigned"));
}

LAPILLI_TEST("ces_ token は期限を延ばさずに入れ替わり、古いほうは使えなくなる") {
	auto& w = world();
	const auto revision = connect();
	const auto first = sso_login(revision);
	const auto token = first.at("enterpriseToken").get<std::string>();
	LAPILLI_CHECK(token.starts_with("ces_") && token.size() == 47);
	const auto key = "enterprise-session:" + lapilli::crypto::sha256_hex(token);
	const auto record = lapilli::json::parse(*w.redis.get(key));
	const auto now = core::now_ms() / 1000;
	const auto expires = record.at("expiresAt").get<std::int64_t>();
	LAPILLI_CHECK(record.size() == 12 && expires <= now + 600 && expires > now + 580);
	const auto ttl = w.redis.command({"TTL", key}).integer;
	LAPILLI_CHECK(ttl <= expires - now + 1 && ttl >= expires - now - 1);
	LAPILLI_CHECK(project_command("verify", with_token(first)) == first.at("session"));
	std::string keys;
	for (const auto& [name, value] : first.at("session").items()) keys += name + " ";
	LAPILLI_CHECK_EQ(keys, std::string("userId projectKey organizationId organizationRole authTime amr expiresAt "));

	const auto second = project_command("refresh", with_token(first));
	LAPILLI_CHECK(second.at("session") == first.at("session") && second.at("enterpriseToken") != token);
	LAPILLI_CHECK_EQ(project_refusal("verify", with_token(first)), std::string("401 Enterprise session expired or revoked"));
	// 並んで来た更新は 1 本だけが通り、負けた側の token は残らない。
	const auto live = [&] { return w.redis.command({"KEYS", "enterprise-session:*"}).elements.size(); };
	const auto before = live();
	std::vector<std::future<std::string>> runs;
	for (int i = 0; i < 6; ++i) runs.push_back(std::async(std::launch::async, [&] { return project_refusal("refresh", with_token(second)); }));
	int passed = 0;
	for (auto& run : runs) passed += run.get() == "ok";
	LAPILLI_CHECK_EQ(passed, 1);
	LAPILLI_CHECK_EQ(live(), before);

	const auto third = project_command("login", Json{{"assertion", sso_assertion(revision)}});
	LAPILLI_CHECK_EQ(project_refusal("verify", with_token(third), "other"), std::string("403 Enterprise session belongs to another application"));
	LAPILLI_CHECK(project_command("logout", with_token(third)).at("revoked") == true);
	LAPILLI_CHECK_EQ(project_refusal("logout", with_token(third)), std::string("401 Enterprise session expired or revoked"));
	LAPILLI_CHECK_EQ(project_refusal("verify", Json{{"enterpriseToken", "ordinary.jwt.token"}}), std::string("401 Invalid enterprise session"));
	LAPILLI_CHECK_EQ(project_refusal("verify", Json::object()), std::string("401 Invalid enterprise session"));
	// 壊れた記録・期限を過ぎた記録は受けない。
	for (const auto& patch : {Json{{"extra", 1}}, Json{{"expiresAt", now}}, Json{{"amr", "mfa"}}, Json{{"userId", "x"}}}) {
		Json broken = record;
		broken.update(patch);
		w.redis.set_ex(key, lapilli::json::stringify(broken), 60);
		LAPILLI_CHECK_EQ(project_refusal("verify", with_token(first)), std::string("401 Enterprise session expired or invalid"));
	}
	// Node 版が置いた記録 (同じ形) は使える。
	w.redis.set_ex(key, lapilli::json::stringify(record), 60);
	LAPILLI_CHECK_EQ(project_refusal("verify", with_token(first)), std::string("ok"));
}

LAPILLI_TEST("接続・対応付け・所属・役割・認証の世代のどれかが変われば、その場で使えなくなる") {
	auto& w = world();
	const std::string changed = "401 Enterprise session expired or authorization changed";
	const auto after = [&](const std::function<void()>& change) {
		const auto session = with_token(sso_login(connect()));
		change();
		return project_refusal("verify", session);
	};
	LAPILLI_CHECK_EQ(after([&] { w.db.query("UPDATE organization_members SET role = 'maintainer' WHERE user_id = $1", {alice}); }), changed);
	LAPILLI_CHECK_EQ(after([&] { w.db.query("UPDATE organization_members SET joined_at = now() WHERE user_id = $1", {alice}); }), changed);
	LAPILLI_CHECK_EQ(after([&] { w.db.query("DELETE FROM organization_members WHERE user_id = $1", {alice}); }), std::string("403 Organization membership is required"));
	LAPILLI_CHECK_EQ(after([&] { w.db.query("UPDATE users SET mfa_revision = mfa_revision + 1 WHERE id = $1", {alice}); }), changed);
	LAPILLI_CHECK_EQ(after([&] { w.db.query("UPDATE enterprise_connections SET revision = gen_random_uuid()"); }), changed);
	LAPILLI_CHECK_EQ(after([&] { w.db.query("UPDATE enterprise_connections SET is_active = false"); }), std::string("403 Enterprise connection is disabled or missing"));
	LAPILLI_CHECK_EQ(after([&] { w.db.query("UPDATE oidc_clients SET is_active = false WHERE client_id = 'sso-client'"); }),
	                 std::string("403 Enterprise application or OIDC client is disabled or changed"));
	LAPILLI_CHECK_EQ(after([&] { w.db.query("UPDATE enterprise_identities SET revision = gen_random_uuid()"); }), changed);
	LAPILLI_CHECK_EQ(after([&] { LAPILLI_CHECK(project_command("revoke_user", Json{{"userId", alice}}).at("revoked") == true); }),
	                 std::string("403 Cloudflare identity has not been assigned to an active organization member"));
	LAPILLI_CHECK(project_command("revoke_user", Json{{"userId", bob}}).at("revoked") == false);
	LAPILLI_CHECK_EQ(project_refusal("revoke_user", Json{{"userId", "x"}}), std::string("400 Invalid user ID"));
	LAPILLI_CHECK_EQ(project_refusal("revoke_user", Json::object()), std::string("400 userId is required"));
}

LAPILLI_TEST("古い認証・別人の認証ではセッションを出さない") {
	auto& w = world();
	const auto revision = connect();
	sso_login(revision);
	const auto attempt = [&](const Json& patch) { return project_refusal("login", Json{{"assertion", sso_assertion(revision, patch)}}); };
	const std::string stale = "401 Cloudflare authentication predates the current membership or credentials";
	LAPILLI_CHECK_EQ(attempt(Json{{"cr_user_id", bob}}), stale);
	LAPILLI_CHECK_EQ(attempt(Json{{"cr_auth_revision", 999}}), stale);
	w.db.query("UPDATE organization_members SET joined_at = now() WHERE user_id = $1", {alice});
	LAPILLI_CHECK_EQ(attempt(Json{{"auth_time", core::now_ms() / 1000 - 60}}), stale);
	LAPILLI_CHECK_EQ(attempt(Json{{"cr_connection_revision", cf_subject}}),
	                 std::string("401 Cloudflare assertion, authentication method, or authentication time could not be verified"));
	LAPILLI_CHECK_EQ(project_refusal("login", Json{{"assertion", "x"}}, "other"), std::string("403 Enterprise connection is disabled or missing"));
	// 1 分に 60 回まで。
	std::string last;
	for (int i = 0; i < 61; ++i) last = project_refusal("login", Json::object());
	LAPILLI_CHECK_EQ(last, std::string("429 Rate limit exceeded. Please try again later."));
	w.db.query("DELETE FROM enterprise_connections");
}

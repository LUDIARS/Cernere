// Domain: oidc-provider
// OIDC と MCP OAuth を端から端まで (実際の Postgres / Redis、127.0.0.1 の C++ サーバ):
// authorize → 同意 → code → token → userinfo、企業接続、connector・端末・grant、refresh の端末確認と再使用、
// 管理用の /auth モジュール、署名鍵の保存と公開。server/tests/{oidc,auth/oidc-*,enterprise/oidc-policy} の振る舞いを移した。

#include <filesystem>
#include <future>
#include <map>
#include <memory>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/x509.h>

#include "app/consent_flow.hpp"
#include "app/mcp.hpp"
#include "app/oidc_clients.hpp"
#include "app/oidc_keys.hpp"
#include "app/passkey.hpp"
#include "app/ws_server.hpp"
#include "core/bcrypt.hpp"
#include "core/integer.hpp"
#include "core/jwt.hpp"
#include "core/mcp_challenge.hpp"
#include "core/rsa.hpp"
#include "core/time.hpp"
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
using Json = lapilli::json::Json;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

namespace {

const std::string admin = "aaaaaaaa-0000-4000-8000-000000000001";
const std::string alice = "bbbbbbbb-0000-4000-8000-000000000002"; // メールと Google の本人確認あり。連携の主
const std::string phone = "cccccccc-0000-4000-8000-000000000003"; // alice と連携 (番号 = alice)
const std::string bob = "dddddddd-0000-4000-8000-000000000004";   // メールなし
const std::string pending = "eeeeeeee-0000-4000-8000-000000000005";
const std::string org = "0f0f0f0f-0000-4000-8000-000000000009";
const std::string redirect_uri = "https://app.example/cb";
const std::string resource = "https://dashboard.example/mcp";
const std::string verifier(43, 'x');

std::string challenge_of(const std::string& text) { return lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(text)); }

struct World {
	app::Config config;
	io::PgPool db{test::env_or_empty("CR_TEST_DATABASE_URL")};
	io::Redis redis{io::parse_redis_url(test::env_or_empty("CR_TEST_REDIS_URL"), std::nullopt)};
	std::unique_ptr<app::SessionStore> sessions;
	std::unique_ptr<app::OidcKeys> keys;
	app::SessionRegistry registry;
	app::ProjectRegistry projects;
	app::ProjectDispatcher project_dispatcher;
	std::unique_ptr<app::Dispatcher> dispatcher;
	std::unique_ptr<app::WsServer> server, disabled;
	unsigned short port = 0, disabled_port = 0;

	World() {
		config.jwt_secret = "live-oidc-secret";
		config.frontend_url = "http://localhost:5173";
		config.oidc_issuer = "https://id.example";
		config.trusted_proxies.insert("127.0.0.1");
		config.secret_key = core::secret_box::decode_key(std::string(32, 'k'));
		redis.command({"FLUSHDB"});
		db.exec_script("DROP SCHEMA IF EXISTS public CASCADE; CREATE SCHEMA public;");
		const std::filesystem::path migrations = test::env_or_empty("CR_MIGRATIONS_DIR");
		io::run_migrations(db, migrations, [](const std::string&) {}, io::skipped_migrations_from(migrations, test::kFreshDbSkip));
		for (const auto& [id, login, role, access] :
		     {std::tuple{admin, "root", "admin", "active"}, {alice, "alice", "general", "active"}, {phone, "alice-phone", "general", "active"},
		      {bob, "bob", "general", "active"}, {pending, "pat", "general", "pending"}}) {
			db.query("INSERT INTO users (id, login, display_name, role, access_status) VALUES ($1, $2, $2, $3, $4)",
			         {id, std::string(login), std::string(role), std::string(access)});
		}
		db.query("UPDATE users SET email = 'alice@example.com', google_id = 'g-1', display_name = 'Alice' WHERE id = $1", {alice});
		db.query("INSERT INTO account_federations (id, subject_id, primary_user_id) VALUES ('99999999-0000-4000-8000-000000000009', $1, $1)", {alice});
		for (const auto& user : {alice, phone}) {
			db.query("INSERT INTO account_federation_members (federation_id, user_id, joined_via) VALUES ('99999999-0000-4000-8000-000000000009', $1, 'founder')",
			         {user});
		}
		for (const auto* key : {"dashboard", "foreign"}) {
			db.query("INSERT INTO managed_projects (key, storage_slug, name, client_id, client_secret_hash) VALUES ($1, $1, $1, $1, $2)",
			         {std::string(key), core::bcrypt::hash("service-secret", 4)});
		}
		keys = std::make_unique<app::OidcKeys>(app::OidcKeys::load(db, config));
		sessions = std::make_unique<app::SessionStore>(redis, db, config);
		dispatcher = std::make_unique<app::Dispatcher>(db, *sessions, config);
		app::oidc::register_client_commands(*dispatcher, *keys);
		app::mcp::register_mcp_commands(*dispatcher);
		app::register_consent(*dispatcher);
		const auto make = [this](const app::OidcKeys* oidc_keys, unsigned short& bound) {
			auto made = std::make_unique<app::WsServer>(
			    app::ServerDeps{config, db, redis, *sessions, *dispatcher, registry, projects, project_dispatcher, oidc_keys});
			bound = made->listen("127.0.0.1", 0);
			made->start();
			return made;
		};
		server = make(keys.get(), port);
		disabled = make(nullptr, disabled_port);
	}

	/** いまの世代の利用者 token。at_ms があれば、その時刻に MFA まで済ませた証拠を載せる。 */
	std::string token_for(const std::string& user, std::optional<std::int64_t> at_ms = std::nullopt, const Json& amr = Json::array({"pop", "mfa"})) {
		const auto rows = db.query("SELECT role, auth_epoch, mfa_revision FROM users WHERE id = $1", {user});
		const std::int64_t revision = cr::core::require_integer<std::int64_t>(*rows.at(0, "mfa_revision"));
		Json c = Json::object();
		c["sub"] = user;
		c["role"] = *rows.at(0, "role");
		c["authEpoch"] = cr::core::require_integer<std::int64_t>(*rows.at(0, "auth_epoch"));
		c["mfaRevision"] = revision;
		c["tokenType"] = "user_access";
		if (at_ms) c["authentication"] = Json{{"authTime", *at_ms / 1000}, {"authTimeMs", *at_ms}, {"amr", amr}, {"revision", revision}};
		return core::jwt::sign_hs256(c, config.jwt_secret, core::now_ms() / 1000, 900);
	}

	/** /auth のコマンドを 1 つ実行する。proof が要る操作には、その場で発行したものを渡す。 */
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

	/** 失敗したコマンドの status と文言 ("403 …")。成功なら "ok"。 */
	std::string refusal(const std::string& user, const std::string& module, const std::string& action, const Json& payload,
	                    const std::string& proof_resource = {}) {
		try {
			command(user, module, action, payload, proof_resource);
		} catch (const app::AppError& e) {
			return std::to_string(e.status()) + " " + e.what();
		}
		return "ok";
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

	[[nodiscard]] std::string header(const char* name) const {
		const auto it = raw.find(name);
		return it == raw.end() ? std::string() : std::string(it->value());
	}
	[[nodiscard]] std::string error() const {
		return body.is_object() && body.contains("error") ? body.at("error").get<std::string>() : std::string();
	}
};

using Headers = std::vector<std::pair<std::string, std::string>>;

Reply request(http::verb verb, const std::string& target, const std::string& body = {}, const Headers& headers = {}, unsigned short port = 0) {
	asio::io_context io;
	tcp::socket socket(io);
	socket.connect({asio::ip::make_address("127.0.0.1"), port != 0 ? port : world().port});
	http::request<http::string_body> req{verb, target, 11};
	req.set(http::field::host, "127.0.0.1");
	for (const auto& [name, value] : headers) req.set(name, value);
	req.body() = body;
	req.prepare_payload();
	http::write(socket, req);
	beast::flat_buffer buffer;
	Reply r;
	http::read(socket, buffer, r.raw);
	r.status = static_cast<int>(r.raw.result_int());
	r.body = lapilli::json::try_parse(r.raw.body()).value_or(Json());
	return r;
}

Headers bearer(const std::string& token) { return {{"Authorization", "Bearer " + token}}; }
Reply get(const std::string& target, const Headers& headers = {}) { return request(http::verb::get, target, {}, headers); }
Reply post_json(const std::string& target, const Json& body, Headers headers = {}) {
	headers.emplace_back("Content-Type", "application/json");
	return request(http::verb::post, target, lapilli::json::stringify(body), headers);
}
using Form = std::vector<std::pair<std::string, std::string>>;
Reply post_form(const std::string& target, const Form& form, Headers headers = {}) {
	headers.emplace_back("Content-Type", "application/x-www-form-urlencoded");
	return request(http::verb::post, target, lapilli::url::serialize_query(form), headers);
}

std::string basic(const std::string& id, const std::string& secret) {
	return "Basic " + lapilli::crypto::base64_encode(lapilli::url::encode_uri_component(id) + ":" + lapilli::url::encode_uri_component(secret));
}

/** Location の query の値。 */
std::string location_param(const std::string& location, const char* name) {
	const auto url = lapilli::url::parse(location);
	return url ? lapilli::url::query_get(lapilli::url::parse_query(url->search), name).value_or("") : std::string();
}

struct App {
	std::string id, secret;
};

App register_app(const std::string& name, const Json& extra = Json::object()) {
	Json payload{{"name", name}, {"redirectUris", Json::array({redirect_uri})}};
	payload.update(extra);
	const Json made = world().command(admin, "oidc_client", "register", payload);
	return {made.at("client").at("clientId").get<std::string>(), made.at("clientSecret").is_null() ? "" : made.at("clientSecret").get<std::string>()};
}

std::string authorize_url(const App& app, const Form& extra = {}) {
	Form query{{"response_type", "code"}, {"client_id", app.id}, {"redirect_uri", redirect_uri}, {"scope", "openid email profile"}, {"state", "s 1"}};
	for (const auto& [name, value] : extra) {
		std::erase_if(query, [&](const auto& item) { return item.first == name; });
		query.emplace_back(name, value);
	}
	return "/oidc/authorize?" + lapilli::url::serialize_query(query);
}

/** authorize して request_id を得る。 */
std::string begin(const App& app, const Form& extra = {}) {
	const auto r = get(authorize_url(app, extra));
	LAPILLI_CHECK_EQ(r.status, 302);
	const auto location = r.header("Location");
	LAPILLI_CHECK(location.starts_with("http://localhost:5173/oidc/consent?request_id="));
	return location_param(location, "request_id");
}

Reply approve(const std::string& request_id, const std::string& token, const Json& extra = Json::object()) {
	Json body{{"request_id", request_id}};
	body.update(extra);
	return post_json("/api/auth/oidc/approve", body, bearer(token));
}

std::string code_from(const Reply& approved) {
	LAPILLI_CHECK_EQ(approved.status, 200);
	const auto location = approved.body.at("redirectTo").get<std::string>();
	LAPILLI_CHECK(location.starts_with(redirect_uri + "?code="));
	return location_param(location, "code");
}

Reply redeem(const App& app, const std::string& code, const Form& extra = {}) {
	Form form{{"grant_type", "authorization_code"}, {"code", code}, {"redirect_uri", redirect_uri}};
	form.insert(form.end(), extra.begin(), extra.end());
	return post_form("/oidc/token", form, {{"Authorization", basic(app.id, app.secret)}});
}

/** JWKS の kid の鍵で署名を確かめ、id_token の中身を返す。 */
Json verified_id_token(const std::string& token) {
	const auto parts = lapilli::text::split(token, '.');
	LAPILLI_CHECK_EQ(parts.size(), 3U);
	const Json header = lapilli::json::parse(*lapilli::crypto::base64url_decode(parts.at(0)));
	const Json jwks = get("/.well-known/jwks.json").body;
	bool verified = false;
	for (const auto& jwk : jwks.at("keys")) {
		if (jwk.at("kid") != header.at("kid")) continue;
		verified = core::rsa::Key::public_from_jwk(jwk).verify_sha256(parts.at(0) + "." + parts.at(1), *lapilli::crypto::base64url_decode(parts.at(2)));
	}
	LAPILLI_CHECK(verified);
	return lapilli::json::parse(*lapilli::crypto::base64url_decode(parts.at(1)));
}

void bump_epoch(const std::string& user) { world().db.query("UPDATE users SET auth_epoch = auth_epoch + 1 WHERE id = $1", {user}); }

// ── MCP ──

struct Device {
	std::shared_ptr<EVP_PKEY> key{EVP_EC_gen("P-256"), EVP_PKEY_free};

	[[nodiscard]] std::string public_key() const {
		unsigned char* der = nullptr;
		const int size = i2d_PUBKEY(key.get(), &der);
		std::string out = lapilli::crypto::base64url_encode(std::string(der, der + size));
		OPENSSL_free(der);
		return out;
	}
};

struct Mcp {
	App app;
	std::string connector_id, device_id, resource_uri;
	Device device;
};

/** 専用の resource と connector、alice の端末をもつ公開 client。 */
Mcp make_mcp(const std::string& name, bool require_challenge = true) {
	auto& w = world();
	Mcp m;
	m.resource_uri = resource + "/" + name;
	m.app = register_app(name, {{"token_endpoint_auth_method", "none"}});
	const Json connector = w.command(admin, "mcp_connector", "create",
	                                 {{"project_key", "dashboard"}, {"resource", m.resource_uri}, {"allowed_permissions", {"mcp:dashboard:read", "mcp:dashboard:write"}},
	                                  {"require_device_challenge", require_challenge}},
	                                 "dashboard");
	m.connector_id = connector.at("connectorId").get<std::string>();
	const auto key = m.device.public_key();
	m.device_id = w.command(alice, "mcp_device", "register", {{"public_key", key}}, key).at("device_id").get<std::string>();
	return m;
}

Form mcp_query(const Mcp& m) {
	return {{"resource", m.resource_uri}, {"scope", "mcp:dashboard:read mcp:dashboard:write mcp:other:read"}, {"code_challenge", challenge_of(verifier)},
	        {"code_challenge_method", "S256"}};
}

Reply mcp_token(const Mcp& m, const std::string& code, const Form& extra = {}) {
	Form form{{"grant_type", "authorization_code"}, {"code", code}, {"redirect_uri", redirect_uri}, {"client_id", m.app.id}};
	if (std::ranges::none_of(extra, [](const auto& item) { return item.first == "code_verifier"; })) form.emplace_back("code_verifier", verifier);
	form.insert(form.end(), extra.begin(), extra.end());
	return post_form("/oidc/token", form);
}

std::string mcp_code(const Mcp& m, const std::string& user = alice) {
	return code_from(approve(begin(m.app, mcp_query(m)), world().token_for(user), {{"mcp_permissions", {"mcp:dashboard:read", "mcp:other:read"}}}));
}

struct Tokens {
	std::string access, refresh;
};
Tokens tokens_of(const Reply& r) {
	LAPILLI_CHECK_EQ(r.status, 200);
	return {r.body.at("access_token").get<std::string>(), r.body.at("refresh_token").get<std::string>()};
}

Reply refresh(const Mcp& m, const std::string& token, Json extra = Json::object()) {
	extra["grant_type"] = "refresh_token";
	extra["client_id"] = m.app.id;
	extra["refresh_token"] = token;
	return post_json("/oidc/token", extra);
}

Reply challenge(const Mcp& m, const std::string& token) {
	return post_json("/oidc/mcp/refresh/challenge", {{"client_id", m.app.id}, {"device_id", m.device_id}, {"refresh_token", token}});
}

/** 端末確認を受けて答えまで作る。 */
Json answer(const Mcp& m, const std::string& token) {
	const auto r = challenge(m, token);
	LAPILLI_CHECK_EQ(r.status, 200);
	return {{"device_id", m.device_id},
	        {"challenge_id", r.body.at("challenge_id")},
	        {"challenge_response", core::mcp_challenge::decrypt(r.body, m.app.id, m.device.key.get())}};
}

Reply introspect(const Mcp& m, const std::string& token, const std::string& project = "dashboard", const std::string& secret = "service-secret",
                 const std::string& suffix = {}) {
	return post_form("/oidc/introspect", {{"token", token}, {"resource", m.resource_uri + suffix}}, {{"Authorization", basic(project, secret)}});
}
bool active(const Reply& r) {
	LAPILLI_CHECK_EQ(r.status, 200);
	return r.body.at("active").get<bool>();
}

} // namespace

LAPILLI_TEST("discovery, JWKS and preflight; everything is 503 while the provider has no key") {
	for (const auto* path : {"/.well-known/openid-configuration", "/.well-known/oauth-authorization-server"}) {
		const auto r = get(path);
		LAPILLI_CHECK(r.status == 200 && r.body.at("issuer") == "https://id.example");
		LAPILLI_CHECK(r.header("Access-Control-Allow-Origin") == "*" && r.header("Cache-Control") == "public, max-age=300");
	}
	const auto jwks = get("/.well-known/jwks.json");
	LAPILLI_CHECK_EQ(jwks.body.at("keys").size(), 1U);
	LAPILLI_CHECK(!jwks.body.at("keys").at(0).contains("d") && jwks.body.at("keys").at(0).at("alg") == "RS256");
	for (const auto* path : {"/oidc/token", "/oidc/register", "/oidc/introspect", "/oidc/revoke", "/oidc/mcp/refresh/challenge"}) {
		const auto r = request(http::verb::options, path);
		LAPILLI_CHECK(r.status == 204 && r.header("Access-Control-Allow-Origin") == "*" && r.header("Access-Control-Allow-Credentials").empty());
	}
	LAPILLI_CHECK_EQ(request(http::verb::options, "/api/auth/oidc/approve").header("Access-Control-Allow-Origin"), std::string("http://localhost:5173"));
	for (const auto* path : {"/.well-known/jwks.json", "/oidc/authorize", "/oidc/userinfo", "/api/auth/oidc/request"}) {
		const auto r = request(http::verb::get, path, {}, {}, world().disabled_port);
		LAPILLI_CHECK(r.status == 503 && r.error() == "oidc_disabled");
	}
	LAPILLI_CHECK_EQ(request(http::verb::post, "/oidc/token", "{}", {}, world().disabled_port).status, 503);
}

LAPILLI_TEST("signing keys: persisted encrypted, reused, concurrent insert adopted, retired keys only within the token lifetime") {
	auto& w = world();
	const auto stored = w.db.query("SELECT kid, private_key_pem FROM oidc_signing_keys");
	LAPILLI_CHECK(stored.size() == 1 && stored.rows[0][1]->find("PRIVATE KEY") == std::string::npos);
	LAPILLI_CHECK(app::OidcKeys::load(w.db, w.config).jwks() == w.keys->jwks());

	const auto old = core::rsa::Key::generate();
	const std::string sealed = core::secret_box::encrypt(*w.config.secret_key, old.private_pem());
	// 公開鍵の列は信用しない (別の値が入っていても、秘密鍵から作る)。
	w.db.query("INSERT INTO oidc_signing_keys (kid, private_key_pem, public_key_pem, retired_at) VALUES ('recent', $1, 'tampered', now() - interval '59 minutes'), "
	           "('expired', $1, 'x', now() - interval '61 minutes'), ('broken', 'not-sealed', 'x', now())",
	           {sealed});
	const auto keys = app::OidcKeys::load(w.db, w.config);
	const Json published = keys.jwks().at("keys");
	LAPILLI_CHECK(published.size() == 2 && published.at(1).at("kid") == "recent" && published.at(1).at("n") == old.public_jwk().at("n"));
	LAPILLI_CHECK(keys.status().at("keys").at(1).at("current") == false);
	w.db.query("DELETE FROM oidc_signing_keys WHERE NOT is_current");

	// 2 つのプロセスが同時に最初の鍵を作っても、同じ 1 本に揃う。
	w.db.query("DELETE FROM oidc_signing_keys");
	const auto load = [&] { return app::OidcKeys::load(w.db, w.config).jwks(); };
	auto one = std::async(std::launch::async, load), two = std::async(std::launch::async, load);
	const Json first = one.get();
	LAPILLI_CHECK(first.at("keys").size() == 1 && first == two.get());
	LAPILLI_CHECK_EQ(w.db.query("SELECT 1 FROM oidc_signing_keys").size(), 1U);

	app::Config no_secret = w.config;
	no_secret.secret_key.reset();
	LAPILLI_CHECK(!app::OidcKeys::load(w.db, no_secret).enabled());
	app::Config from_env = no_secret;
	from_env.oidc_keys.signing = old;
	from_env.oidc_keys.kid = "env";
	LAPILLI_CHECK(app::OidcKeys::load(w.db, from_env).status().at("activeKid") == "env");
	from_env.oidc_keys.enabled = false;
	LAPILLI_CHECK(!app::OidcKeys::load(w.db, from_env).enabled());

	LAPILLI_CHECK_EQ(w.refusal(alice, "oidc_keys", "status", Json::object()), std::string("403 System admin required"));
	LAPILLI_CHECK(w.command(admin, "oidc_keys", "status", Json::object()).at("enabled") == true);
	LAPILLI_CHECK_EQ(w.refusal(admin, "oidc_keys", "rotate", Json::object()), std::string("400 Unknown oidc_keys action: rotate"));
}

LAPILLI_TEST("oidc_client: admin only, redirect and scope rules, secret shown once, rotation, disable, proofs") {
	auto& w = world();
	const auto refused = [&](const Json& payload) { return w.refusal(admin, "oidc_client", "register", payload); };
	LAPILLI_CHECK_EQ(w.refusal(alice, "oidc_client", "list", Json::object()), std::string("403 System admin required"));
	LAPILLI_CHECK_EQ(refused({{"name", " "}}), std::string("400 name is required"));
	LAPILLI_CHECK_EQ(refused({{"name", "x"}}), std::string("400 redirect_uris must be an array"));
	const auto uri = [&](const std::string& value) { return refused({{"name", "x"}, {"redirect_uris", Json::array({value})}}); };
	LAPILLI_CHECK_EQ(uri("http://app.example/cb"), std::string("400 redirect_uri must use https (got http://app.example/cb)"));
	LAPILLI_CHECK_EQ(uri("https://app.example/cb#x"), std::string("400 redirect_uri must not contain a fragment: https://app.example/cb#x"));
	LAPILLI_CHECK_EQ(uri("nope"), std::string("400 invalid redirect_uri: nope"));
	LAPILLI_CHECK_EQ(uri(" "), std::string("400 at least one redirect_uri is required"));
	LAPILLI_CHECK_EQ(refused({{"name", "x"}, {"redirectUris", {redirect_uri}}, {"scopes", {"admin"}}}), std::string("400 unsupported scope: admin"));

	const Json made = w.command(admin, "oidc_client", "register",
	                            {{"name", " Portal "}, {"redirect_uris", {"http://localhost:3000/cb"}}, {"scopes", {"email"}}});
	const Json client = made.at("client");
	const std::string id = client.at("clientId").get<std::string>(), secret = made.at("clientSecret").get<std::string>();
	LAPILLI_CHECK(id.starts_with("oidc_") && id.size() == 29 && secret.size() == 43);
	LAPILLI_CHECK(client.at("name") == "Portal" && client.at("scopes") == Json::array({"openid", "email"}) && client.at("consentMode") == "off");
	LAPILLI_CHECK(client.at("mcpOnly") == false && client.at("tokenEndpointAuthMethod") == "client_secret_basic" && client.at("lastUsedAt").is_null());
	const auto row = w.db.query("SELECT client_secret_hash, created_by::text FROM oidc_clients WHERE client_id = $1", {id});
	LAPILLI_CHECK(core::bcrypt::compare(secret, *row.rows[0][0]) && row.rows[0][1] == admin);
	LAPILLI_CHECK(lapilli::json::stringify(w.command(admin, "oidc_client", "list", Json::object())).find(*row.rows[0][0]) == std::string::npos);

	const Json target{{"clientId", id}};
	LAPILLI_CHECK_EQ(w.refusal(admin, "oidc_client", "rotate_secret", target), std::string("403 Action authentication required"));
	const Json rotated = w.command(admin, "oidc_client", "rotate_secret", target, id);
	LAPILLI_CHECK(rotated.at("clientSecret") != secret);
	Json uris = target;
	uris["redirectUris"] = Json::array({redirect_uri});
	LAPILLI_CHECK(w.command(admin, "oidc_client", "update_redirect_uris", uris, id).at("redirectUris") == Json::array({redirect_uri}));
	LAPILLI_CHECK(w.command(admin, "oidc_client", "disable", target, id).at("isActive") == false);
	const App app{id, rotated.at("clientSecret").get<std::string>()};
	auto page = get(authorize_url(app));
	LAPILLI_CHECK(page.status == 400 && page.raw.body().find("<p>Unknown or inactive client_id</p>") != std::string::npos);
	LAPILLI_CHECK(w.command(admin, "oidc_client", "enable", target).at("isActive") == true);
	LAPILLI_CHECK_EQ(w.refusal(admin, "oidc_client", "enable", {{"clientId", "missing"}}), std::string("404 OIDC client not found"));

	const auto open = register_app("public", {{"token_endpoint_auth_method", "none"}});
	LAPILLI_CHECK(open.secret.empty());
	LAPILLI_CHECK_EQ(w.refusal(admin, "oidc_client", "rotate_secret", {{"clientId", open.id}}, open.id), std::string("400 Public clients have no secret"));
	const auto log = w.db.query("SELECT params::text FROM operation_logs WHERE method = 'Oidc_client.Register' AND status = 'ok' LIMIT 1");
	LAPILLI_CHECK(!log.empty());
}

LAPILLI_TEST("authorize: unsafe requests stop here, protocol errors go back to the redirect_uri") {
	const auto app = register_app("Errors <b>");
	LAPILLI_CHECK(get("/oidc/authorize").raw.body().find("client_id is required") != std::string::npos);
	const auto mismatch = get(authorize_url(app, {{"redirect_uri", redirect_uri + "/"}}));
	LAPILLI_CHECK(mismatch.status == 400 && mismatch.header("Location").empty() && mismatch.header("Content-Type") == "text/html; charset=utf-8");
	const auto error = [&](const Form& extra) {
		const auto r = get(authorize_url(app, extra));
		LAPILLI_CHECK(r.status == 302 && r.header("Location").starts_with(redirect_uri + "?error=") && r.header("Cache-Control") == "no-store");
		LAPILLI_CHECK_EQ(location_param(r.header("Location"), "state"), std::string("s 1"));
		return location_param(r.header("Location"), "error");
	};
	LAPILLI_CHECK_EQ(error({{"response_type", "token"}}), std::string("unsupported_response_type"));
	LAPILLI_CHECK_EQ(error({{"scope", "email"}}), std::string("invalid_scope"));
	LAPILLI_CHECK_EQ(error({{"code_challenge", challenge_of(verifier)}, {"code_challenge_method", "plain"}}), std::string("invalid_request"));
	LAPILLI_CHECK_EQ(error({{"code_challenge", "short"}, {"code_challenge_method", "S256"}}), std::string("invalid_request"));
	LAPILLI_CHECK_EQ(error({{"prompt", "none"}}), std::string("interaction_required"));
	LAPILLI_CHECK_EQ(error({{"prompt", "none login"}}), std::string("invalid_request"));
	LAPILLI_CHECK_EQ(error({{"max_age", "-1"}}), std::string("invalid_request"));
	LAPILLI_CHECK_EQ(error({{"max_age", "9007199254740993"}}), std::string("invalid_request"));
	LAPILLI_CHECK_EQ(error({{"target_project_key", "dashboard"}}), std::string("invalid_target"));
}

LAPILLI_TEST("code flow: consent, id_token, userinfo, one-time code, federation subject, deny") {
	auto& w = world();
	const auto app = register_app("Portal");
	const Form pkce{{"code_challenge", challenge_of(verifier)}, {"code_challenge_method", "S256"}, {"nonce", "n-1"}};
	const auto id = begin(app, pkce);
	const Json stored = lapilli::json::parse(*w.redis.get("oidc:req:" + id));
	std::string order;
	for (const auto& [key, value] : stored.items()) order += key + " ";
	LAPILLI_CHECK_EQ(order, std::string("createdAtMs forceReauth clientId redirectUri scope state nonce codeChallenge codeChallengeMethod "));

	auto info = get("/api/auth/oidc/request?request_id=" + id);
	LAPILLI_CHECK(info.status == 200 && info.body.at("clientName") == "Portal" && info.body.at("reauthenticationRequired") == true);
	LAPILLI_CHECK(info.body.at("consent").is_null() && !info.body.contains("mcp"));
	LAPILLI_CHECK(info.header("Access-Control-Allow-Origin") == "http://localhost:5173" && info.header("Access-Control-Allow-Credentials") == "true");
	info = get("/api/auth/oidc/request?request_id=" + id, bearer(w.token_for(phone)));
	LAPILLI_CHECK(info.body.at("reauthenticationRequired") == false && info.body.at("scopes") == Json::array({"openid", "email", "profile"}));
	LAPILLI_CHECK_EQ(get("/api/auth/oidc/request?request_id=missing").status, 404);
	LAPILLI_CHECK_EQ(get("/api/auth/oidc/request?request_id=" + id, bearer("bad")).status, 401);

	LAPILLI_CHECK_EQ(post_json("/api/auth/oidc/approve", {{"request_id", id}}).status, 401);
	LAPILLI_CHECK_EQ(approve("", w.token_for(phone)).error(), std::string("request_id is required"));
	const auto refused = approve(id, w.token_for(pending));
	LAPILLI_CHECK(refused.status == 403 && refused.body.at("code") == "approval_required");
	const auto code = code_from(approve(id, w.token_for(phone)));
	LAPILLI_CHECK_EQ(approve(id, w.token_for(phone)).error(), std::string("Invalid or expired authorization request"));

	const auto issued = redeem(app, code, {{"code_verifier", verifier}});
	LAPILLI_CHECK(issued.status == 200 && issued.header("Cache-Control") == "no-store" && issued.body.at("expires_in") == 3600);
	LAPILLI_CHECK(issued.body.at("scope") == "openid email profile" && issued.body.at("token_type") == "Bearer");
	const Json claims = verified_id_token(issued.body.at("id_token").get<std::string>());
	// sub は連携番号、名前とメールは主のアカウントのもの。
	LAPILLI_CHECK(claims.at("sub") == alice && claims.at("email") == "alice@example.com" && claims.at("email_verified") == true && claims.at("name") == "Alice");
	LAPILLI_CHECK(claims.at("iss") == "https://id.example" && claims.at("aud") == app.id && claims.at("nonce") == "n-1" && !claims.contains("amr"));
	LAPILLI_CHECK(claims.at("exp").get<std::int64_t>() - claims.at("iat").get<std::int64_t>() == 3600);
	const auto access = issued.body.at("access_token").get<std::string>();
	const auto me = get("/oidc/userinfo", bearer(access));
	LAPILLI_CHECK(me.status == 200 && me.body.at("sub") == alice && !me.body.contains("picture"));
	LAPILLI_CHECK(!w.command(admin, "oidc_client", "list", Json::object()).empty());
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM oidc_clients WHERE client_id = $1 AND last_used_at IS NOT NULL", {app.id}).size() == 1);

	LAPILLI_CHECK_EQ(redeem(app, code, {{"code_verifier", verifier}}).error(), std::string("invalid_grant"));
	const auto anonymous = get("/oidc/userinfo");
	LAPILLI_CHECK(anonymous.status == 401 && anonymous.header("WWW-Authenticate") == "Bearer error=\"invalid_token\"");

	bump_epoch(phone);
	LAPILLI_CHECK_EQ(get("/oidc/userinfo", bearer(access)).status, 401);

	const auto denied = post_json("/api/auth/oidc/deny", {{"request_id", begin(app)}});
	LAPILLI_CHECK(denied.status == 200 && location_param(denied.body.at("redirectTo").get<std::string>(), "error") == "access_denied");
	const auto no_mail = redeem(app, code_from(approve(begin(app), w.token_for(bob))));
	const Json synthetic = verified_id_token(no_mail.body.at("id_token").get<std::string>());
	LAPILLI_CHECK(synthetic.at("cr_access_email") == bob + "@users.id.example" && !synthetic.contains("email"));
}

LAPILLI_TEST("token: client authentication, repeated parameters, wrong client, redirect and verifier") {
	auto& w = world();
	const auto app = register_app("Token"), other = register_app("Other");
	const auto code = [&](const Form& extra = {}) { return code_from(approve(begin(app, extra), w.token_for(bob))); };
	const Form base{{"grant_type", "authorization_code"}, {"code", "x"}, {"redirect_uri", redirect_uri}};

	auto r = post_form("/oidc/token", base);
	LAPILLI_CHECK(r.status == 401 && r.error() == "invalid_client" && r.header("WWW-Authenticate") == "Basic realm=\"Cernere\"");
	LAPILLI_CHECK_EQ(post_form("/oidc/token", base, {{"Authorization", basic(app.id, "wrong")}}).status, 401);
	LAPILLI_CHECK_EQ(post_form("/oidc/token", base, {{"Authorization", "Bearer x"}}).status, 401);
	auto both = base;
	both.emplace_back("client_secret", app.secret);
	LAPILLI_CHECK_EQ(post_form("/oidc/token", both, {{"Authorization", basic(app.id, app.secret)}}).status, 401);
	auto repeated = base;
	repeated.emplace_back("code", "y");
	LAPILLI_CHECK_EQ(post_form("/oidc/token", repeated).body.at("error_description").get<std::string>(), std::string("Repeated OAuth parameter"));
	LAPILLI_CHECK_EQ(request(http::verb::post, "/oidc/token", "[]", {{"Content-Type", "application/json"}}).error(), std::string("invalid_request"));
	LAPILLI_CHECK_EQ(post_json("/oidc/token", {{"grant_type", "password"}}).error(), std::string("unsupported_grant_type"));
	LAPILLI_CHECK_EQ(post_json("/oidc/token", {{"grant_type", 1}}).error(), std::string("invalid_request"));
	LAPILLI_CHECK_EQ(request(http::verb::post, "/oidc/token", std::string(33000, 'a')).body.at("error_description").get<std::string>(),
	                 std::string("Request body too large"));

	LAPILLI_CHECK_EQ(redeem(other, code()).error(), std::string("invalid_grant"));
	Form wrong_redirect{{"grant_type", "authorization_code"}, {"code", code()}, {"redirect_uri", redirect_uri + "?"}};
	LAPILLI_CHECK_EQ(post_form("/oidc/token", wrong_redirect, {{"Authorization", basic(app.id, app.secret)}}).error(), std::string("invalid_grant"));
	const Form pkce{{"code_challenge", challenge_of(verifier)}, {"code_challenge_method", "S256"}};
	LAPILLI_CHECK_EQ(redeem(app, code(pkce)).error(), std::string("invalid_grant"));
	LAPILLI_CHECK_EQ(redeem(app, code(pkce), {{"code_verifier", std::string(43, 'y')}}).error(), std::string("invalid_grant"));
	// 本文の client_secret (client_secret_post) も受ける。
	Form posted{{"grant_type", "authorization_code"}, {"code", code(pkce)}, {"redirect_uri", redirect_uri}, {"code_verifier", verifier},
	            {"client_id", app.id}, {"client_secret", app.secret}};
	LAPILLI_CHECK_EQ(post_form("/oidc/token", posted).status, 200);

	const auto revoked = code();
	bump_epoch(bob);
	r = redeem(app, revoked);
	LAPILLI_CHECK(r.error() == "invalid_grant" && r.body.at("error_description") == "Authorizing session was revoked");
}

LAPILLI_TEST("consent: an enforcing client needs a decision, and a denied scope is dropped now and later") {
	auto& w = world();
	const auto app = register_app("Consenting");
	const Json declaration = lapilli::json::parse(R"({"version":1,"permissions":[
	  {"key":"oidc.email","level":"recommended","purpose":"連絡","visible_to":["self"]},
	  {"key":"oidc.profile","level":"recommended","purpose":"表示","visible_to":["self"]}]})");
	Json update{{"clientId", app.id}, {"consentMode", "enforce"}, {"consent", declaration}};
	LAPILLI_CHECK(w.command(admin, "oidc_client", "update_consent", update, app.id).at("consentMode") == "enforce");
	update["consentMode"] = "maybe";
	LAPILLI_CHECK_EQ(w.refusal(admin, "oidc_client", "update_consent", update, app.id), std::string("400 consentMode must be off, warn or enforce"));

	const auto id = begin(app);
	const auto info = get("/api/auth/oidc/request?request_id=" + id, bearer(w.token_for(phone)));
	LAPILLI_CHECK(info.body.at("consent").is_object());
	const auto missing = approve(id, w.token_for(phone));
	LAPILLI_CHECK(missing.status == 403 && missing.body.at("code") == "consent_required");
	LAPILLI_CHECK_EQ(approve(id, w.token_for(phone), {{"recommended", "oidc.email"}}).status, 400);
	const auto issued = redeem(app, code_from(approve(id, w.token_for(phone), {{"recommended", {"oidc.email"}}})));
	LAPILLI_CHECK_EQ(issued.body.at("scope").get<std::string>(), std::string("openid email"));
	// 同意は連携番号で持つので、別の端末のアカウントでもそのまま使える。
	LAPILLI_CHECK_EQ(approve(begin(app), w.token_for(alice)).status, 200);

	const auto access = issued.body.at("access_token").get<std::string>();
	LAPILLI_CHECK(get("/oidc/userinfo", bearer(access)).body.contains("email"));
	const Json subject{{"subjectKind", "oidc_client"}, {"subjectKey", app.id}};
	LAPILLI_CHECK(w.command(alice, "consent", "get", subject).at("satisfied") == true);
	Json withdraw = subject;
	withdraw["recommended"] = Json::array();
	w.command(alice, "consent", "decide", withdraw, "oidc_client:" + app.id);
	LAPILLI_CHECK(!get("/oidc/userinfo", bearer(access)).body.contains("email"));
}

LAPILLI_TEST("enterprise connection: verified facts reach the token, and every step re-checks session, membership and connection") {
	auto& w = world();
	const std::string callback = "https://team.cloudflareaccess.com/cdn-cgi/access/callback";
	const Json made = w.command(admin, "oidc_client", "register", {{"name", "Access"}, {"redirectUris", {callback}}});
	const App app{made.at("client").at("clientId").get<std::string>(), made.at("clientSecret").get<std::string>()};
	w.db.query("INSERT INTO organizations (id, name, slug, created_by) VALUES ($1, 'Org', 'org', $2)", {org, admin});
	w.db.query("INSERT INTO organization_members (organization_id, user_id, role) VALUES ($1, $2, 'member')", {org, alice});
	w.db.query("INSERT INTO enterprise_connections (project_key, organization_id, oidc_client_id, team_domain, audience, max_authentication_age, "
	           "max_session_seconds, is_active, revision) VALUES ('dashboard', $1, $2, 'team.cloudflareaccess.com', 'aud', 600, 300, true, gen_random_uuid())",
	           {org, app.id});
	const auto start = [&](const Form& extra = {}) {
		Form query = extra;
		query.emplace_back("redirect_uri", callback);
		return location_param(get(authorize_url(app, query)).header("Location"), "request_id");
	};
	const auto now = [] { return core::now_ms(); };
	const auto code = [&] {
		const auto r = approve(start(), w.token_for(alice, now() - 1000));
		LAPILLI_CHECK_EQ(r.status, 200);
		return location_param(r.body.at("redirectTo").get<std::string>(), "code");
	};
	const auto swap = [&](const std::string& value) {
		return post_form("/oidc/token", {{"grant_type", "authorization_code"}, {"code", value}, {"redirect_uri", callback}},
		                 {{"Authorization", basic(app.id, app.secret)}});
	};

	const auto pending_id = start();
	const auto info = get("/api/auth/oidc/request?request_id=" + pending_id, bearer(w.token_for(alice)));
	LAPILLI_CHECK(info.body.at("reauthenticationRequired") == true && info.body.contains("authenticationMessage"));
	LAPILLI_CHECK_EQ(approve(pending_id, w.token_for(alice)).status, 401);
	LAPILLI_CHECK_EQ(approve(pending_id, w.token_for(alice, now() - 1000, Json::array({"pwd"}))).status, 401);
	LAPILLI_CHECK_EQ(approve(pending_id, w.token_for(alice, now() - 601'000)).status, 401);
	LAPILLI_CHECK_EQ(approve(pending_id, w.token_for(bob, now() - 1000)).error(), std::string("Organization membership is required"));
	LAPILLI_CHECK_EQ(approve(start({{"prompt", "login"}}), w.token_for(alice, now() - 1000)).status, 401);
	LAPILLI_CHECK_EQ(approve(start({{"max_age", "1"}}), w.token_for(alice, now() - 5000)).status, 401);

	const auto issued = swap(code());
	LAPILLI_CHECK(issued.status == 200 && issued.body.at("expires_in").get<int>() <= 300 && issued.body.at("expires_in").get<int>() > 290);
	const Json claims = verified_id_token(issued.body.at("id_token").get<std::string>());
	LAPILLI_CHECK(claims.at("cr_project") == "dashboard" && claims.at("cr_organization") == org && claims.at("cr_organization_role") == "member");
	LAPILLI_CHECK(claims.at("cr_user_id") == alice && claims.at("amr") == Json::array({"pop", "mfa"}) && claims.at("cr_auth_revision") == 0);
	const auto access = issued.body.at("access_token").get<std::string>();
	LAPILLI_CHECK(get("/oidc/userinfo", bearer(access)).body.at("cr_organization_role") == "member");

	auto waiting = code();
	w.db.query("UPDATE organization_members SET role = 'admin' WHERE user_id = $1", {alice});
	LAPILLI_CHECK_EQ(swap(waiting).body.at("error_description").get<std::string>(), std::string("authentication expired or authorization changed"));
	LAPILLI_CHECK_EQ(get("/oidc/userinfo", bearer(access)).status, 401);
	waiting = code();
	w.db.query("UPDATE enterprise_connections SET revision = gen_random_uuid()");
	LAPILLI_CHECK_EQ(swap(waiting).error(), std::string("invalid_grant"));
	waiting = code();
	w.db.query("DELETE FROM enterprise_connections");
	LAPILLI_CHECK_EQ(swap(waiting).error(), std::string("invalid_grant"));
}

LAPILLI_TEST("MCP registration: host policy, metadata, public and confidential clients, rate limit per source") {
	const auto from = [](const char* ip, const Json& body) { return post_json("/oidc/register", body, {{"CF-Connecting-IP", ip}}); };
	const Json uris = Json::array({"https://claude.ai/cb"});
	LAPILLI_CHECK_EQ(from("192.0.2.1", {{"redirect_uris", {"https://off-list.example/cb"}}}).error(), std::string("invalid_redirect_uri"));
	LAPILLI_CHECK_EQ(from("192.0.2.1", Json::object()).error(), std::string("invalid_redirect_uri"));
	LAPILLI_CHECK_EQ(from("192.0.2.1", {{"redirect_uris", uris}, {"grant_types", {"refresh_token"}}}).error(), std::string("invalid_client_metadata"));
	LAPILLI_CHECK_EQ(from("192.0.2.1", {{"redirect_uris", uris}, {"response_types", {"token"}}}).error(), std::string("invalid_client_metadata"));
	const auto open = from("192.0.2.1", {{"redirect_uris", uris}, {"token_endpoint_auth_method", "none"}});
	LAPILLI_CHECK(open.status == 201 && !open.body.contains("client_secret") && open.body.at("client_name") == "MCP client");
	LAPILLI_CHECK(std::llabs(open.body.at("client_id_issued_at").get<std::int64_t>() - core::now_ms() / 1000) < 5);
	const auto confidential = from("192.0.2.1", {{"redirect_uris", uris}, {"client_name", " Tool "}});
	LAPILLI_CHECK(confidential.body.at("client_secret_expires_at") == 0 && confidential.body.at("client_name") == "Tool");
	const auto row = world().db.query("SELECT mcp_only, created_by FROM oidc_clients WHERE client_id = $1", {confidential.body.at("client_id").get<std::string>()});
	LAPILLI_CHECK(row.rows[0][0] == "t" && !row.rows[0][1]);
	for (int i = 0; i < 20; ++i) from("192.0.2.2", Json::object());
	const auto limited = from("192.0.2.2", Json::object());
	LAPILLI_CHECK(limited.status == 429 && limited.error() == "slow_down");
	LAPILLI_CHECK_EQ(from("192.0.2.3", Json::object()).status, 400);
}

LAPILLI_TEST("mcp_connector, mcp_device and mcp_grant: roles, validation, proofs and duplicates") {
	auto& w = world();
	const Json base{{"project_key", "dashboard"}, {"resource", resource}, {"allowed_permissions", {"mcp:dashboard:read", "mcp:dashboard:read"}}};
	const auto create = [&](const Json& patch, const std::string& user = admin) {
		Json payload = base;
		payload.update(patch);
		return w.refusal(user, "mcp_connector", "create", payload, payload.at("project_key").get<std::string>());
	};
	LAPILLI_CHECK_EQ(create(Json::object(), alice), std::string("403 System admin required"));
	LAPILLI_CHECK_EQ(create({{"resource", "http://dashboard.example/mcp"}}), std::string("400 Invalid resource"));
	LAPILLI_CHECK_EQ(create({{"allowed_permissions", {"Bad"}}}), std::string("400 Invalid allowed_permissions"));
	LAPILLI_CHECK_EQ(create({{"access_token_ttl_sec", 1801}}), std::string("400 Invalid access_token_ttl_sec"));
	LAPILLI_CHECK_EQ(create({{"refresh_token_ttl_sec", 0}}), std::string("400 Invalid refresh_token_ttl_sec"));
	LAPILLI_CHECK_EQ(create({{"project_key", "missing"}}), std::string("404 Active project not found"));
	LAPILLI_CHECK_EQ(create({{"client_id", "missing"}}), std::string("404 Active OIDC client not found"));
	const Json made = w.command(admin, "mcp_connector", "create", base, "dashboard");
	LAPILLI_CHECK(made.at("allowedPermissions") == Json::array({"mcp:dashboard:read"}) && made.at("clientId").is_null());
	LAPILLI_CHECK(made.at("requireDeviceChallenge") == true && made.at("accessTokenTtlSec") == 1800 && made.at("refreshTokenTtlSec") == 2592000);
	LAPILLI_CHECK_EQ(create(Json::object()), std::string("409 An MCP connector already owns this resource and client"));
	LAPILLI_CHECK(!w.command(admin, "mcp_connector", "list", Json::object()).empty());
	const std::string id = made.at("connectorId").get<std::string>();
	LAPILLI_CHECK_EQ(w.refusal(admin, "mcp_connector", "set_active", {{"connector_id", id}, {"is_active", false}}), std::string("403 Action authentication required"));
	LAPILLI_CHECK(w.command(admin, "mcp_connector", "update_permissions", {{"connector_id", id}, {"allowed_permissions", Json::array()}}, id)
	                  .at("allowedPermissions").empty());

	const Device device;
	LAPILLI_CHECK_EQ(w.refusal(alice, "mcp_device", "register", {{"public_key", "x"}}, "x"), std::string("400 Invalid device public key"));
	const auto key = device.public_key();
	const Json device_id = w.command(alice, "mcp_device", "register", {{"public_key", key}}, key).at("device_id");
	LAPILLI_CHECK(w.command(alice, "mcp_device", "list", Json::object()).at(0).at("revoked_at").is_null());
	LAPILLI_CHECK(w.command(alice, "mcp_device", "revoke", {{"device_id", device_id}}, device_id.get<std::string>()).at("revoked") == true);
	LAPILLI_CHECK(w.command(alice, "mcp_device", "list", Json::object()).at(0).at("revoked_at").is_string());
	LAPILLI_CHECK_EQ(w.db.query("SELECT params::text FROM operation_logs WHERE method = 'Mcp_device.Register' AND status = 'ok' LIMIT 1").rows[0][0].value(),
	                 std::string("{\"redacted\": true}"));
	LAPILLI_CHECK_EQ(w.refusal(alice, "mcp_grant", "list", {{"user_id", bob}}), std::string("403 System admin required"));
	LAPILLI_CHECK(w.command(admin, "mcp_grant", "list", {{"user_id", bob}}).empty());
}

LAPILLI_TEST("MCP authorization: exact audience, PKCE, explicit permissions; tokens carry no id_token") {
	auto& w = world();
	const auto m = make_mcp("authorize");
	const auto error = [&](const Form& patch) {
		Form query = mcp_query(m);
		query.insert(query.end(), patch.begin(), patch.end());
		return location_param(get(authorize_url(m.app, query)).header("Location"), "error");
	};
	LAPILLI_CHECK_EQ(error({{"code_challenge", ""}}), std::string("invalid_request"));
	LAPILLI_CHECK_EQ(error({{"target_project_key", "foreign"}}), std::string("invalid_target"));
	LAPILLI_CHECK_EQ(error({{"resource", m.resource_uri + "/"}}), std::string("invalid_target"));
	LAPILLI_CHECK_EQ(error({{"scope", "openid mcp:other:read"}}), std::string("invalid_scope"));
	LAPILLI_CHECK_EQ(error({{"device_id", "x"}}), std::string("invalid_request"));

	const auto id = begin(m.app, mcp_query(m));
	const auto info = get("/api/auth/oidc/request?request_id=" + id).body;
	LAPILLI_CHECK(info.at("mcp").at("projectKey") == "dashboard" && info.at("mcp").at("permissions") == Json::array({"mcp:dashboard:read", "mcp:dashboard:write"}));
	LAPILLI_CHECK_EQ(approve(id, w.token_for(alice)).error(), std::string("Select at least one MCP permission"));
	Form foreign_device = mcp_query(m);
	foreign_device.emplace_back("device_id", m.device_id);
	LAPILLI_CHECK_EQ(approve(begin(m.app, foreign_device), w.token_for(bob), {{"mcp_permissions", {"mcp:dashboard:read"}}}).status, 403);

	LAPILLI_CHECK_EQ(mcp_token(m, mcp_code(m), {{"code_verifier", std::string(43, 'y')}}).error(), std::string("invalid_grant"));
	LAPILLI_CHECK_EQ(mcp_token(m, mcp_code(m), {{"resource", resource + "/foreign"}}).error(), std::string("invalid_target"));
	LAPILLI_CHECK_EQ(mcp_token(m, mcp_code(m), {{"client_secret", "x"}}).error(), std::string("invalid_client"));
	const auto issued = mcp_token(m, mcp_code(m), {{"resource", m.resource_uri}});
	LAPILLI_CHECK(issued.body.at("scope") == "mcp:dashboard:read" && issued.body.at("expires_in") == 1800 && !issued.body.contains("id_token"));
	const auto tokens = tokens_of(issued);
	LAPILLI_CHECK(tokens.access.starts_with("crma_") && tokens.access.size() == 48 && tokens.refresh.starts_with("crmr_"));
	// 平文は DB にも Redis の鍵にも残さない。
	const auto hashes = w.db.query("SELECT access_token_hash FROM mcp_grants WHERE access_token_hash = $1", {tokens.access});
	LAPILLI_CHECK(hashes.empty() && w.redis.command({"KEYS", "*" + tokens.access + "*"}).elements.empty());

	const Json grants = w.command(alice, "mcp_grant", "list", Json::object());
	LAPILLI_CHECK(grants.at(0).at("clientId") == m.app.id && grants.at(0).at("permissions") == Json::array({"mcp:dashboard:read"}) && grants.at(0).at("revokedAt").is_null());
	const std::string grant_id = grants.at(0).at("grantId").get<std::string>();
	LAPILLI_CHECK_EQ(w.refusal(bob, "mcp_grant", "revoke", {{"grant_id", grant_id}}, grant_id), std::string("404 MCP grant not found"));
	LAPILLI_CHECK(active(introspect(m, tokens.access)));
	w.command(alice, "mcp_grant", "revoke", {{"grant_id", grant_id}}, grant_id);
	LAPILLI_CHECK(!active(introspect(m, tokens.access)));
}

LAPILLI_TEST("MCP refresh: the challenge is bound to the device and used once; replaying a used token revokes the family") {
	auto& w = world();
	const auto m = make_mcp("refresh");
	const auto first = tokens_of(mcp_token(m, mcp_code(m)));
	const auto required = refresh(m, first.refresh);
	LAPILLI_CHECK(required.error() == "device_challenge_required" && required.body.at("challenge_endpoint") == "https://id.example/oidc/mcp/refresh/challenge");
	LAPILLI_CHECK_EQ(post_json("/oidc/mcp/refresh/challenge", {{"client_id", m.app.id}, {"device_id", app::random_uuid()}, {"refresh_token", first.refresh}}).error(),
	                 std::string("invalid_grant"));
	LAPILLI_CHECK_EQ(post_json("/oidc/mcp/refresh/challenge", {{"client_id", m.app.id}}).error(), std::string("invalid_request"));
	LAPILLI_CHECK(challenge(m, first.refresh).body.at("expires_in") == 60);

	Json wrong = answer(m, first.refresh);
	const Json right = wrong;
	wrong["challenge_response"] = "cernere-mcp-refresh:" + std::string(43, 'z');
	LAPILLI_CHECK_EQ(refresh(m, first.refresh, wrong).error(), std::string("invalid_grant"));
	LAPILLI_CHECK_EQ(refresh(m, first.refresh, right).error(), std::string("invalid_grant")); // もう使った確認

	const auto second = tokens_of(refresh(m, first.refresh, answer(m, first.refresh)));
	LAPILLI_CHECK(!active(introspect(m, first.access)));
	const auto seen = introspect(m, second.access);
	LAPILLI_CHECK(active(seen) && seen.body.at("device_id") == m.device_id && seen.body.at("cr_user_id") == alice && seen.body.at("display_name") == "Alice");
	LAPILLI_CHECK_EQ(refresh(m, first.refresh).error(), std::string("invalid_grant"));
	LAPILLI_CHECK(!active(introspect(m, second.access)));
	LAPILLI_CHECK_EQ(refresh(m, second.refresh).error(), std::string("invalid_grant"));

	// 同時に 2 つ来たら、通るのは 1 つだけで、残りは再使用とみなして全部を失効させる。
	const auto racing = tokens_of(mcp_token(m, mcp_code(m)));
	const Json one = answer(m, racing.refresh), two = answer(m, racing.refresh);
	auto a = std::async(std::launch::async, [&] { return refresh(m, racing.refresh, one); });
	auto b = std::async(std::launch::async, [&] { return refresh(m, racing.refresh, two); });
	const Reply ra = a.get(), rb = b.get();
	LAPILLI_CHECK((ra.status == 200) != (rb.status == 200));
	LAPILLI_CHECK_EQ((ra.status == 200 ? rb : ra).error(), std::string("invalid_grant"));
	LAPILLI_CHECK(!active(introspect(m, tokens_of(ra.status == 200 ? ra : rb).access)));

	// 端末を失効させると、その端末の grant も使えなくなる。
	const auto last = tokens_of(mcp_token(m, mcp_code(m), {{"device_id", m.device_id}}));
	LAPILLI_CHECK(active(introspect(m, last.access)));
	w.command(alice, "mcp_device", "revoke", {{"device_id", m.device_id}}, m.device_id);
	LAPILLI_CHECK(!active(introspect(m, last.access)));
}

LAPILLI_TEST("MCP refresh without a device until the connector requires one; narrowed permissions apply at once") {
	auto& w = world();
	const auto m = make_mcp("open", false);
	auto tokens = tokens_of(mcp_token(m, mcp_code(m)));
	LAPILLI_CHECK_EQ(refresh(m, tokens.refresh, {{"resource", resource}}).error(), std::string("invalid_target"));
	tokens = tokens_of(refresh(m, tokens.refresh));
	LAPILLI_CHECK(introspect(m, tokens.access).body.at("device_id").is_null());
	w.command(admin, "mcp_connector", "update_permissions", {{"connector_id", m.connector_id}, {"allowed_permissions", {"mcp:dashboard:write"}}}, m.connector_id);
	LAPILLI_CHECK(!active(introspect(m, tokens.access)));
	LAPILLI_CHECK_EQ(refresh(m, tokens.refresh).error(), std::string("invalid_scope"));
	w.command(admin, "mcp_connector", "update_permissions", {{"connector_id", m.connector_id}, {"allowed_permissions", {"mcp:dashboard:read"}}}, m.connector_id);
	w.db.query("UPDATE mcp_connectors SET require_device_challenge = true WHERE connector_id = $1", {m.connector_id});
	LAPILLI_CHECK_EQ(refresh(m, tokens.refresh).error(), std::string("device_challenge_required"));
	w.db.query("UPDATE mcp_refresh_tokens SET expires_at = now() - interval '1 second'");
	LAPILLI_CHECK_EQ(refresh(m, tokens.refresh).error(), std::string("invalid_grant"));
}

LAPILLI_TEST("MCP introspection and revocation are limited to the audience and the owning client") {
	auto& w = world();
	const auto m = make_mcp("inspect", false);
	const auto tokens = tokens_of(mcp_token(m, mcp_code(m)));
	const auto seen = introspect(m, tokens.access);
	LAPILLI_CHECK(active(seen) && seen.body.at("permissions") == Json::array({"mcp:dashboard:read"}) && seen.body.at("project_key") == "dashboard");
	LAPILLI_CHECK(!active(introspect(m, tokens.access, "foreign")));
	LAPILLI_CHECK(!active(introspect(m, tokens.access, "dashboard", "service-secret", "/")));
	LAPILLI_CHECK(!active(introspect(m, tokens.refresh)));
	LAPILLI_CHECK_EQ(introspect(m, tokens.access, "dashboard", "wrong").status, 401);
	LAPILLI_CHECK_EQ(post_form("/oidc/introspect", {{"token", tokens.access}}).status, 401);

	const auto other = register_app("Other public", {{"token_endpoint_auth_method", "none"}});
	const auto revoke = [&](const std::string& client, const std::string& token) { return post_form("/oidc/revoke", {{"client_id", client}, {"token", token}}); };
	LAPILLI_CHECK_EQ(revoke(m.app.id, "").error(), std::string("invalid_request"));
	LAPILLI_CHECK_EQ(revoke(other.id, tokens.access).status, 200);
	LAPILLI_CHECK(active(introspect(m, tokens.access)));
	const auto done = revoke(m.app.id, tokens.refresh);
	LAPILLI_CHECK(done.status == 200 && done.raw.body().empty());
	LAPILLI_CHECK(!active(introspect(m, tokens.access)));

	const auto again = tokens_of(mcp_token(m, mcp_code(m)));
	w.command(admin, "mcp_connector", "set_active", {{"connector_id", m.connector_id}, {"is_active", false}}, m.connector_id);
	w.command(admin, "mcp_connector", "set_active", {{"connector_id", m.connector_id}, {"is_active", true}}, m.connector_id);
	LAPILLI_CHECK(!active(introspect(m, again.access))); // 止めたときに失効し、戻しても生き返らない
	const auto epoch = tokens_of(mcp_token(m, mcp_code(m)));
	bump_epoch(alice);
	LAPILLI_CHECK(!active(introspect(m, epoch.access)));
	LAPILLI_CHECK_EQ(refresh(m, epoch.refresh).error(), std::string("invalid_grant"));
}

LAPILLI_TEST("client の口の回数は、client と接続元の組ごとに数える") {
	auto& w = world();
	const auto app = register_app("Limited"), other = register_app("Unlimited");
	const auto spend = [&w](const std::string& action, const std::string& client, const char* count) {
		w.redis.set_ex("ratelimit:mcp-oauth:" + action + ":" + lapilli::crypto::sha256_hex(client) + ":127.0.0.1", count, 60);
	};
	const auto status = [](const std::string& path, const App& client, Headers headers = {}) {
		headers.emplace_back("Authorization", basic(client.id, client.secret));
		const auto r = post_form(path, {{"grant_type", "authorization_code"}, {"code", "x"}, {"redirect_uri", redirect_uri}, {"token", "x"}}, headers);
		return std::pair(r.status, r.error());
	};
	const std::pair limited(429, std::string("slow_down"));
	for (const auto& [action, count] : std::map<std::string, const char*>{{"token", "600"}, {"revoke", "600"}, {"introspect", "6000"}}) {
		const auto path = "/oidc/" + action;
		LAPILLI_CHECK(status(path, app) != limited);
		spend(action, app.id, count);
		LAPILLI_CHECK(status(path, app) == limited);
		LAPILLI_CHECK(status(path, other) != limited);
		// ほかの接続元が使い切っても、その client は止まらない。
		LAPILLI_CHECK(status(path, app, {{"CF-Connecting-IP", "192.0.2.9"}}) != limited);
	}
}

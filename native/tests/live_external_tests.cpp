// Domain: authentication
// 外部の本人確認を端から端まで (実際の Postgres / Redis、127.0.0.1 の C++ サーバ、外の相手だけは決めた応答):
// アカウント連携の開始と callback、企業接続の管理とセッション。
// server/tests/auth/{oauth-link,oauth-state} の振る舞いを移した。Cloudflare Access の assertion だけのログインは無い (PORTING.md §4)。

#include <future>

#include "app/enterprise_session.hpp"
#include "app/google_oidc.hpp"
#include "core/integer.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"
#include "live_world.hpp"

using namespace cr;
using namespace cr::test;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

namespace {

const std::string carol = "dddddddd-0000-4000-8000-000000000004"; // 有効なパスキーがある
const std::string hub = "corp-hub";
const std::string team = "example.cloudflareaccess.com";
const std::string cf_certs = "https://" + team + "/cdn-cgi/access/certs";
const std::string google_certs = "https://www.googleapis.com/oauth2/v3/certs";
const std::string google_token = "https://oauth2.googleapis.com/token";
const std::string github_token = "https://github.com/login/oauth/access_token";
const std::string github_user = "https://api.github.com/user";
const std::string discord_token = "https://discord.com/api/oauth2/token";
const std::string discord_user = "https://discord.com/api/users/@me";
const std::string verifier(43, 'v');

std::string s256(const std::string& text) { return lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(text)); }

void prepare(World& w) {
	auto& config = w.config;
	auto& db = w.db;
	const auto& c = test::external_data().at("link").at("config");
	const auto client = [&c](const std::string& name) {
		return app::Config::OAuthClient{c.at(name + "ClientId").get<std::string>(), c.at(name + "ClientSecret").get<std::string>(),
		                                c.at(name + "RedirectUri").get<std::string>()};
	};
	config.github = client("github");
	config.google = client("google");
	config.discord = client("discord");
	db.query("INSERT INTO users (id, login, display_name, access_status) VALUES ($1, 'carol', 'carol', 'active')", {carol});
	db.query("INSERT INTO passkeys (id, user_id, credential_id, public_key) VALUES (gen_random_uuid(), $1, 'cred-carol', '\\x00')", {carol});
	db.query("INSERT INTO managed_projects (key, storage_slug, name, client_id, client_secret_hash, schema_definition) VALUES "
	         "($1, 'corp_hub', 'Hub', 'hub-client', 'x', $2::jsonb), ('other', 'other', 'Other', 'other-client', 'x', $2::jsonb)",
	         {hub, R"({"hub_url":"https://hub.example.test","composite_origins":["https://hub.example.test"],"profile_access":{"read":["bio"]},)"
	               R"("user_data":{"columns":{"nick":{"type":"text"}}}})"});
	db.query("CREATE TABLE project_data_corp_hub (user_id uuid PRIMARY KEY, nick text)");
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

} // namespace

World& test::world() {
	static World w(prepare);
	return w;
}

LAPILLI_TEST("連携の開始は Node 版と同じ URL を返し、state を browser に結び付ける") {
	auto& w = world();
	const auto& sample = test::external_data().at("link");
	// メールの scope だけは求めない (PORTING.md §4)。
	const std::map<std::string, std::string> scopes{{"github", "read:user"}, {"google", "openid profile"}, {"discord", "identify"}};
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
			if (name == "scope") {
				LAPILLI_CHECK_EQ(value, scopes.at(provider));
				value = *lapilli::url::query_get(lapilli::url::parse_query(want->search), "scope");
			}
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

LAPILLI_TEST("Google の連携は ID token を確かめ、メールは求めず、受け取っても保存しない") {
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
	LAPILLI_CHECK_EQ(link.param("scope"), std::string("openid profile"));
	answer(link);
	LAPILLI_CHECK_EQ(callback("google", link.state, link.cookie).location, frontend + "?linked=google");
	LAPILLI_CHECK_EQ(w.column(alice, "google_id") + "/" + w.column(alice, "google_verified_email"), std::string("g-100/"));
	// PKCE の verifier が、開始の challenge と対になっている。
	const auto form = lapilli::url::parse_query(w.network.sent().front().body);
	LAPILLI_CHECK_EQ(s256(lapilli::url::query_get(form, "code_verifier").value_or("")), link.param("code_challenge"));

	const auto again = callback("google", link.state, link.cookie);
	LAPILLI_CHECK(again.location.starts_with(frontend + "/login/google/callback?error="));
	LAPILLI_CHECK_EQ(again.cookie, std::string("cernere_csrf_state=; Path=/; Max-Age=0"));
	LAPILLI_CHECK_EQ(message_of(again), std::string("Google sign-in expired or already used; start again"));

	// 前に保存されたメールは、同じアカウントを連携し直しても残し、別のアカウントに替えたときだけ外す。
	w.db.query("UPDATE users SET google_verified_email = 'old@example.com' WHERE id = $1", {alice});
	for (const auto& [subject, kept] : {std::pair{"g-100", "old@example.com"}, std::pair{"g-101", ""}, std::pair{"g-100", ""}}) {
		const auto relink = start_link(alice, "google");
		answer(relink, Json{{"sub", subject}, {"email", nullptr}, {"email_verified", nullptr}});
		LAPILLI_CHECK_EQ(callback("google", relink.state, relink.cookie).location, frontend + "?linked=google");
		LAPILLI_CHECK_EQ(w.column(alice, "google_id") + "/" + w.column(alice, "google_verified_email"), std::string(subject) + "/" + kept);
	}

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

LAPILLI_TEST("Cloudflare Access の assertion だけではログインできず、設定の口も無い") {
	auto& w = world();
	// 前に登録された設定と対応付けが DB に残っていても使わない。値は書き換えない。
	w.db.query("INSERT INTO edge_idp_bindings (project_key, provider, team_domain, aud_tags, allowed_email_domains, provisioning) "
	           "VALUES ($1, 'cf_access', $2, '[\"aud-1\"]', '[\"example.co.jp\"]', 'auto')", {hub, team});
	w.db.query("INSERT INTO edge_identities (id, provider, team_domain, email, user_id) VALUES (gen_random_uuid(), 'cf_access', $1, 'alice@example.co.jp', $2)",
	           {team, alice});
	w.network.clear();
	w.network.on(cf_certs, 200, w.jwks());
	const auto users = w.db.query("SELECT 1 FROM users").size();
	const Json claims{{"iss", "https://" + team}, {"aud", Json::array({"aud-1"})}, {"sub", "cf-alice"}, {"email", "alice@example.co.jp"}};
	const Json payload{{"assertion", w.sign(claims)}, {"client_id", "hub-client"}, {"target", "https://hub.example.test"},
	                   {"code_challenge", std::string(43, 'c')}};
	const auto project = [&](const std::string& action) {
		app::ProjectCommandContext ctx{hub, w.db, w.config, w.projects, w.redis, &w.external};
		return refusal([&] { w.project_dispatcher.dispatch(ctx, "auth", action, payload); });
	};
	const std::string retired = "410 This sign-in method has been retired. Sign in with a passkey. ";
	LAPILLI_CHECK_EQ(project("edge_assertion"), retired + "(cloudflare_access)");
	LAPILLI_CHECK_EQ(project("mfa-verify"), retired + "(mfa)");
	LAPILLI_CHECK_EQ(project("login"), retired + "(password)");
	LAPILLI_CHECK(w.network.sent().empty());
	LAPILLI_CHECK_EQ(w.db.query("SELECT 1 FROM users").size(), users);
	for (const char* action : {"list", "register", "update", "enable", "disable", "stale_identities", "purge_user"}) {
		const auto refused = refusal([&] { w.command(admin, "edge_idp", action, Json{{"projectKey", hub}}); });
		LAPILLI_CHECK_EQ(refused.substr(0, 4), std::string("400 "));
	}
	LAPILLI_CHECK_EQ(w.db.query("SELECT 1 FROM edge_idp_bindings WHERE is_active").size(), std::size_t{1});
	LAPILLI_CHECK_EQ(w.db.query("SELECT 1 FROM edge_identities").size(), std::size_t{1});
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
	app::ProjectCommandContext ctx{project, w.db, w.config, w.projects, w.redis, &w.external};
	return w.project_dispatcher.dispatch(ctx, "enterprise", action, payload);
}
std::string project_refusal(const std::string& action, const Json& payload, const std::string& project = hub) {
	return refusal([&] { project_command(action, payload, project); });
}

/** Access が alice のログインを中継した assertion。 */
std::string sso_assertion(const std::string& revision, const Json& patch = Json::object()) {
	auto& w = world();
	Json facts{{"amr", Json::array({"pop", "mfa"})}, {"auth_time", core::now_ms() / 1000 - 5}, {"cr_auth_revision", cr::core::require_integer<std::int64_t>(w.column(alice, "mfa_revision"))},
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
	{
		// 保存先に届かないときは、資格の誤りと違う答えにする。
		auto& w = world();
		cr::io::Redis unreachable(cr::io::parse_redis_url("redis://127.0.0.1:1", std::nullopt));
		app::ProjectCommandContext ctx{hub, w.db, w.config, w.projects, unreachable, &w.external};
		LAPILLI_CHECK_EQ(refusal([&] { w.project_dispatcher.dispatch(ctx, "enterprise", "verify", with_token(first)); }),
		                 std::string("503 Enterprise session is temporarily unavailable"));
	}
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

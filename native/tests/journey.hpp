// Domain: native-live-verification
#pragma once
// ブラウザで人の手順をなぞる試験が、どれも使うもの: 動いているサーバ、登録とログイン、サービスの側。
//
//   CR_JOURNEY_SITE   ブラウザが開く画面のアドレス
//   CR_JOURNEY_BACKEND   画面のアドレスを試験の側で受けて渡す先。公開のときと同じ https のアドレスを、証明書なしで試すために使う。無ければ、画面のアドレスへ直に向かう
//   CR_JOURNEY_DATABASE_URL / CR_JOURNEY_REDIS_URL   そのサーバが使う、試験専用の DB と Redis (中身を書き換える)
//   CR_BROWSER        ブラウザ。無ければ、いつもの置き場所
// tests/journeys.sh がサーバを起動し、これらを渡して全部の試験を走らせる。

#include <iostream>

#include "browser.hpp"
#include "core/bcrypt.hpp"
#include "io/pg.hpp"
#include "io/redis.hpp"
#include "lapilli/test/check.hpp"
#include "lapilli/url.hpp"
#include "live_env.hpp"
#include "portus/net.hpp"

namespace cr::test {

using Json = lapilli::json::Json;

static const RequireEnv needed{"CR_JOURNEY_SITE", "CR_JOURNEY_DATABASE_URL", "CR_JOURNEY_REDIS_URL"};

inline const std::string service = "https://service.example.test"; // 画面はテストが用意する。外へはつながらない
inline const std::string stranger = "https://stranger.example.test";
inline const std::string service_secret = "journey-secret";

struct Site {
	std::string address = env_or_empty("CR_JOURNEY_SITE");
	io::PgPool db{env_or_empty("CR_JOURNEY_DATABASE_URL")};
	io::Redis redis{io::parse_redis_url(env_or_empty("CR_JOURNEY_REDIS_URL"), std::nullopt)};
	/** 試験がブラウザを通さずに呼ぶときのアドレス。 */
	std::string server = env_or_empty("CR_JOURNEY_BACKEND").empty() ? address : env_or_empty("CR_JOURNEY_BACKEND");
	Browser browser{address, env_or_empty("CR_JOURNEY_BACKEND")};

	Site() {
		const auto secret = core::bcrypt::hash(service_secret, 4);
		db.query("INSERT INTO oidc_clients (client_id, client_secret_hash, name, redirect_uris) VALUES ('journey-oidc', $1, 'Journey OIDC', $2::jsonb) ON CONFLICT (client_id) DO UPDATE SET client_secret_hash = excluded.client_secret_hash, redirect_uris = excluded.redirect_uris",
		         {secret, Json::array({service + "/oidc"}).dump()});
		db.query("INSERT INTO managed_projects (key, storage_slug, name, client_id, client_secret_hash, schema_definition) VALUES ('journey', 'journey', 'Journey', 'journey-client', $1, $2::jsonb) "
		         "ON CONFLICT (key) DO UPDATE SET schema_definition = excluded.schema_definition, client_secret_hash = excluded.client_secret_hash",
		         {secret, Json{{"composite_origins", Json::array({service})}, {"hub_url", service}, {"project", {{"key", "journey"}, {"name", "Journey"}}}}.dump()});
	}
};
inline Site& site() {
	static Site made;
	return made;
}

/** サービスの画面。別の窓から届いた知らせを、そのまま覚える。 */
inline std::map<std::string, std::string> service_pages() {
	const std::string page = "<!doctype html><title>service</title><script>window.heard=[];addEventListener('message',event=>heard.push({origin:event.origin,data:event.data}))</script>service";
	return {{service, page}, {stranger, page}};
}

struct Account {
	std::string id, name;
};

/** 新しい人が登録し、管理者の許可まで済ませる。 */
inline Account sign_up(Device& device, const std::string& label, bool approve = true) {
	auto& s = site();
	const std::string name = label + " " + portus::uuidv4().substr(0, 8);
	// 同じ機械から続けて登録するので、回数の上限は試験の間だけ数え直す。
	for (const auto& key : s.redis.command({"KEYS", "ratelimit:*"}).elements) s.redis.command({"DEL", key.str});
	device.open(s.address + "/login");
	device.wait_any({"はじめて使う"});
	device.picture_of_screen("login");
	device.press("はじめて使う");
	device.wait("document.querySelector('input[autocomplete=nickname]')");
	device.picture_of_screen("start", 390);
	device.type("input[autocomplete=nickname]", name);
	device.wait("[...document.querySelectorAll('button')].some(button => button.innerText.trim() === 'はじめる')");
	// 会場の確認がある版では、会場の外から続けることを選ぶ。
	if (device.shows("会場の外から登録を続ける")) device.press("会場の外から登録を続ける");
	device.press("はじめる");
	device.wait("location.pathname === '/onboarding'");
	for (int i = 0; i < 100; ++i) {
		const auto rows = s.db.query("SELECT id::text FROM users WHERE display_name = $1", {name});
		if (!rows.empty()) {
			const Account made{*rows.rows[0][0], name};
			if (approve) s.db.query("UPDATE users SET access_status = 'active' WHERE id = $1", {made.id});
			return made;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
	throw std::runtime_error("the account got no name\n" + device.text());
}

inline void sign_out(Device& device) {
	device.open(site().address + "/devices");
	device.wait("[...document.querySelectorAll('button')].some(button => /^(Logout|ログアウト)$/.test(button.innerText.trim()))");
	device.press(device.offers("Logout") ? "Logout" : "ログアウト");
	device.wait("location.pathname === '/login'");
}

/** ログインの画面から入る。まだログインに使っていないブラウザでは、「スマホでログイン」だけが出る。 */
inline void sign_in(Device& device) {
	device.wait("location.pathname === '/login'");
	device.wait_any({"パスキーでログイン", "スマホでログイン"});
	device.press(device.offers("パスキーでログイン") ? "パスキーでログイン" : "スマホでログイン");
	device.wait("location.pathname !== '/login'");
}

/** 本人だけに開く画面が、中身まで出ているか。 */
inline void expect_signed_in(Device& device, const std::string& name) {
	device.open(site().address + "/profile");
	device.wait("location.pathname === '/profile' && document.body.innerText.includes(" + Device::quoted(name) + ")");
}

/** QR の画像を読む。読み取りは、復旧の画面の「画像ファイルから読み込む」を借りる。 */
inline std::string read_qr(Device& device, const std::string& picture) {
	const std::string typed = "input:not([type=file])";
	device.open(site().address + "/recover/qr");
	device.choose_file("input[type=file]", "qr.png", picture);
	device.wait("document.querySelector(" + Device::quoted(typed) + ").value");
	return device.run("document.querySelector(" + Device::quoted(typed) + ").value").get<std::string>();
}

/** 権限の確認の画面で答える。 */
inline void answer_consent(Device& device, const std::string& answer) {
	device.wait("location.pathname === '/consent'");
	device.wait_text("Journey");
	device.press(answer);
}

/** サービスから始めるログイン。確認の値 (state と PKCE) はサービスが持つ。 */
struct ServiceLogin {
	std::string verifier = lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32));
	std::string state = lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32));
	[[nodiscard]] std::string address(const std::string& where) const {
		return site().address + "/composite/login?" + where + "&client_id=journey-client&state=" + state +
		       "&code_challenge=" + lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(verifier)) + "&code_challenge_method=S256";
	}
	/** 届いた code を、サービスとして引き換える。入った人の id (引き換えられなければ理由)。 */
	[[nodiscard]] std::string redeem(const std::string& code) const {
		const auto post = [](const std::string& path, const Json& body, const std::string& token) {
			portus::FetchRequest request;
			request.method = "POST";
			request.headers = {{"Content-Type", "application/json"}};
			if (!token.empty()) request.headers.emplace_back("Authorization", "Bearer " + token);
			request.body = body.dump();
			const auto reply = portus::fetch(site().server + path, request);
			return lapilli::json::try_parse(reply.body).value_or(Json::object());
		};
		const Json signed_in = post("/api/auth/login", {{"grant_type", "project_credentials"}, {"client_id", "journey-client"}, {"client_secret", service_secret}}, "");
		const Json result = post("/api/auth/exchange", {{"code", code}, {"code_verifier", verifier}}, signed_in.at("accessToken").get<std::string>());
		return result.contains("user") ? result.at("user").at("id").get<std::string>() : result.dump();
	}
};
inline std::string encoded(const std::string& value) { return lapilli::url::encode_uri_component(value); }

/** サービスへ戻ったアドレスの値。 */
inline std::string returned(Device& device, const std::string& name) {
	const auto address = lapilli::url::parse(device.address());
	return address ? lapilli::url::query_get(lapilli::url::parse_query(address->search), name).value_or("") : "";
}

} // namespace cr::test

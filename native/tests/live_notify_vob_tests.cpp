// Domain: login-notification
// ログイン通知の配送と V.O.B (Discord) の登録を端から端まで (実際の Postgres / Redis、127.0.0.1 の C++ サーバ、Discord とメールは決めた応答)。
// server/tests/{notify/alert-message,vob/discord-bot,vob/vob-discord-registration} の振る舞いを移した。

#include <openssl/evp.h>

#include "app/alert_start.hpp"
#include "app/notify.hpp"
#include "app/security_event.hpp"
#include "app/vob.hpp"
#include "core/openssl_bytes.hpp"
#include "live_world.hpp"
#include "sample_data.hpp"
#include "venue_signup_samples.hpp"

using namespace cr;
using namespace cr::test;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

namespace {

const std::string discord_api = "https://discord.com/api/v10";
const std::string organization = "11111111-1111-4111-8111-111111111111";
const std::string application(18, '1'), guild(18, '2'), channel(18, '3'), member_id(18, '9');
const std::string member_url = discord_api + "/guilds/" + guild + "/members/" + member_id;
const std::string notice_url = discord_api + "/channels/" + channel + "/messages";
const std::string dm_url = discord_api + "/users/@me/channels";
const std::string dm_message_url = discord_api + "/channels/555555555555555555/messages";

const Json& data() {
	static const Json parsed = cr::test::sample_data("notify_vob_samples.json");
	return parsed;
}

/** Discord の側の署名鍵。 */
struct DiscordKey {
	std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key{EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519"), EVP_PKEY_free};
	[[nodiscard]] std::string public_hex() const {
		std::string raw(32, '\0');
		std::size_t size = raw.size();
		EVP_PKEY_get_raw_public_key(key.get(), core::openssl_bytes(raw), &size);
		return lapilli::crypto::to_hex(raw);
	}
	[[nodiscard]] std::string sign(const std::string& text) const {
		const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
		std::string out(64, '\0');
		std::size_t size = out.size();
		EVP_DigestSignInit(ctx.get(), nullptr, nullptr, nullptr, key.get());
		EVP_DigestSign(ctx.get(), core::openssl_bytes(out), &size, core::openssl_bytes(std::string_view(text)), text.size());
		return lapilli::crypto::to_hex(out);
	}
};
const DiscordKey& discord_key() {
	static const DiscordKey key;
	return key;
}

/** 接続中のセッションの代わり。 */
struct Sink : app::SessionSink {
	std::vector<Json> received;
	void deliver(Json message) override { received.push_back(std::move(message)); }
	void close(int, const std::string&) override {}
};

app::notify::Notifier notifier(World& w) { return {w.db, w.config, &w.registry, w.network.outbound()}; }

void prepare(World& w) {
	w.config.secret_key = core::secret_box::decode_key(std::string(32, 'k'));
	w.config.public_url = "https://api.id.example.test";
	w.config.discord_alert_bot_token = "alert-bot";
	w.db.query("INSERT INTO organizations (id, name, slug, created_by) VALUES ($1, 'V.O.B', 'vob', $2)", {organization, admin});
	w.db.query("INSERT INTO managed_projects (key, storage_slug, name, client_id, client_secret_hash, schema_definition) VALUES "
	           "('glab', 'glab', 'GLab', 'glab-client', 'x', '{\"service_scopes\":[\"vob-roster:read\"]}'::jsonb), "
	           "('plain', 'plain', 'Plain', 'plain-client', 'x', '{}'::jsonb)");
	app::notify::register_alert_start(*w.dispatcher, notifier(w));
	app::vob::register_commands(*w.dispatcher, w.external);
	app::notify::register_alert_chain(*w.chains, notifier(w));
	app::vob::register_chains(*w.chains, w.external);
	app::register_signup_chain(*w.chains, app::AuthDeps{w.db, *w.sessions, w.config, &w.projects, &w.registry, &w.external});
}

Json bot_settings(const Json& patch = Json::object()) {
	Json p{{"enabled", true}, {"applicationId", application}, {"publicKeyHex", discord_key().public_hex()}, {"botToken", "vob-bot"}, {"guildId", guild},
	       {"organizationId", organization}, {"adminChannelId", channel}, {"approvalWindowDays", 7}};
	p.update(patch);
	return p;
}
Json save_settings(const Json& payload) { return world().command(admin, "discord_bot", "update", payload, "settings"); }

/** 参加から days 日の人として Discord に答えさせる。 */
void joined(int days, const std::string& name = "neko") {
	auto at = core::to_iso8601(core::now_ms() - days * 86'400'000LL);
	at.replace(at.size() - 1, 1, "000+00:00");
	world().network.on(member_url, 200, Json{{"user", Json{{"id", member_id}, {"username", name}}}, {"joined_at", at}});
	world().network.on(notice_url, 200, Json::object());
}

void reset() {
	auto& w = world();
	w.network.clear();
	w.db.query("DELETE FROM discord_bot_settings");
	w.db.query("DELETE FROM vob_registration_tokens");
	w.db.query("UPDATE users SET discord_id = NULL, discord_username = NULL");
	save_settings(bot_settings());
	joined(30);
}

Reply interact(const std::string& body, const Json& patch = Json::object()) {
	const auto at = patch.value("at", std::to_string(core::now_ms() / 1000));
	return request(http::verb::post, "/api/discord/vob/interactions",
	               {{"X-Signature-Ed25519", patch.value("signature", discord_key().sign(at + body))}, {"X-Signature-Timestamp", at}, {"Content-Type", "application/json"}}, body);
}
Reply register_command() {
	return interact(lapilli::json::stringify(Json{{"type", 2}, {"guild_id", guild}, {"data", Json{{"name", "register"}}},
	                                              {"member", Json{{"user", Json{{"id", member_id}, {"username", "neko"}}}}}}));
}
std::string content(const Reply& r) { return r.body.at("data").at("content").get<std::string>(); }
std::string issue() {
	const auto text = content(register_command());
	const auto at = text.find("/start?vob=");
	LAPILLI_CHECK(at != std::string::npos);
	return at == std::string::npos ? "" : text.substr(at + 11, 43);
}

/** 管理者への知らせが届くのを待つ (応答を待たせずに送るため)。 */
std::vector<std::string> notices(std::size_t expected) {
	std::vector<std::string> out;
	for (int i = 0; i < 500; ++i) {
		out.clear();
		for (const auto& r : world().network.sent()) {
			if (r.url == notice_url) out.push_back(lapilli::json::parse(r.body).at("content").get<std::string>());
		}
		if (out.size() >= expected) break;
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	return out;
}

/** 用意した登録の応答と、それに合う begin の記録。 */
Json signup_fields(int sample, const std::string& token) {
	static const Json samples = lapilli::json::parse(venue_signup_samples);
	const auto id = app::random_uuid();
	const Json record{{"challenge", samples.at(static_cast<std::size_t>(sample)).at("challenge")}, {"userId", app::random_uuid()}};
	world().redis.set_ex("passkey:signup:" + id, lapilli::json::stringify(record), 300);
	return Json{{"signupId", id}, {"response", samples.at(static_cast<std::size_t>(sample)).at("response")}, {"vobToken", token}};
}

/** 用意した登録の応答で signup-finish を呼ぶ (signup-begin の記録は、応答に合う challenge で直接置く)。成功できるのは番号ごとに 1 回。 */
Reply sign_up(int sample, const std::string& token, const Json& patch = Json::object()) {
	auto body = signup_fields(sample, token);
	body.update(patch);
	return request(http::verb::post, "/api/auth/passkey/signup-finish", {}, lapilli::json::stringify(body));
}

/** 画面から始めるチェーン。headers が本人の示し方 (Authorization か、ログイン前の鍵)。 */
struct ChainCall {
	std::string path;
	Headers headers;
	std::string chain = app::random_uuid();
	[[nodiscard]] Reply begin(Json fields) const {
		fields["ctx"] = Json{{"chain", chain}, {"call", "1"}, {"unitLimit", 256}, {"waitMs", 5000}};
		auto all = headers;
		all.emplace_back("Origin", frontend);
		return request(http::verb::post, path, all, lapilli::json::stringify(fields));
	}
	[[nodiscard]] Reply read() const { return request(http::verb::get, "/api/chains/" + chain + "/1?afterSeq=0", headers); }
};
/** 段ごとの状態と理由。 */
std::string stages(const Reply& r) {
	std::string out;
	for (const auto& row : r.body.at("trace")) {
		if (row.at("unit") == "1") continue;
		out += (out.empty() ? "" : ", ") + row.at("name").get<std::string>() + " " + row.at("status").get<std::string>();
		if (row.contains("error")) out += " " + row.at("error").at("kind").get<std::string>();
	}
	return out;
}
std::string chain_error(const Reply& r) { return std::to_string(r.status) + " " + r.body.at("error").at("code").get<std::string>(); }

std::string one(const std::string& sql, const io::PgParams& params = {}) {
	const auto rows = world().db.query(sql, params);
	return rows.empty() ? "(none)" : rows.rows[0][0].value_or("(null)");
}

/** 出来事を 1 つ積み、その宛先の行だけを残す。 */
void record_event(const std::string& user, const std::string& kind, const Json& detail) {
	auto& w = world();
	w.db.query("DELETE FROM security_events");
	w.db.transaction([&](io::Database& tx) { app::record_security_event(tx, user, kind, detail); });
}
void add_target(const std::string& user, const std::string& kind, const std::string& address) {
	world().db.query("INSERT INTO login_alert_targets (id, user_id, channel, address, verified_at) VALUES (gen_random_uuid(), $1, $2, $3, now())", {user, kind, address});
}

} // namespace

World& test::world() {
	static World w(prepare);
	return w;
}

LAPILLI_TEST("配送は、接続中の画面と Discord へ 1 回ずつ届け、登録済みのメールへは積まない") {
	auto& w = world();
	const auto n = notifier(w);
	const auto sink = std::make_shared<Sink>();
	w.registry.register_session("s-alice", alice, sink);
	w.db.query("DELETE FROM login_alert_targets");
	add_target(alice, "discord", member_id);
	add_target(alice, "google", "alice@example.test");
	w.network.on(dm_url, 200, Json{{"id", "555555555555555555"}});
	w.network.on(dm_message_url, 200, Json::object());
	record_event(alice, "passkey.added", Json{{"device", "@everyone"}});
	LAPILLI_CHECK_EQ(app::notify::drain_outbox(n), std::size_t{2});
	LAPILLI_CHECK_EQ(app::notify::drain_outbox(n), std::size_t{0});
	LAPILLI_CHECK_EQ(one("SELECT count(*) FROM notification_outbox WHERE delivered_at IS NOT NULL AND leased_until IS NULL AND attempts = 1"), std::string("2"));
	LAPILLI_CHECK_EQ(sink->received.size(), std::size_t{1});
	const auto& event = sink->received.at(0);
	LAPILLI_CHECK(event.at("type") == "event" && event.at("event") == "security_alert");
	const auto& payload = event.at("payload");
	LAPILLI_CHECK((payload.at("kind") == "passkey.added" && payload.at("severity") == "high" && payload.at("detail") == Json{{"device", "@everyone"}}));
	LAPILLI_CHECK_EQ(payload.at("securityUrl").get<std::string>(), frontend + "/security");
	LAPILLI_CHECK_EQ(payload.at("createdAt").get<std::string>(), one("SELECT to_char(created_at AT TIME ZONE 'UTC', 'YYYY-MM-DD\"T\"HH24:MI:SS.MS\"Z\"') FROM security_events"));
	const auto dm = lapilli::json::parse(w.network.sent().back().body);
	LAPILLI_CHECK((dm.at("content").get<std::string>().contains("端末: \\@everyone") && dm.at("allowed_mentions") == Json{{"parse", Json::array()}}));
	w.registry.unregister("s-alice");
	w.network.clear();
}

LAPILLI_TEST("一時の失敗は待って再送し、直らない失敗は止めて宛先に印を付ける") {
	auto& w = world();
	const auto n = notifier(w);
	const auto state = [](const std::string& kind) {
		return one("SELECT concat_ws(' ', attempts, failed_at IS NOT NULL, last_error, round(extract(epoch FROM next_attempt_at - now()))::int BETWEEN 0 AND 60) "
		           "FROM notification_outbox WHERE channel = $1", {kind});
	};
	// Discord が時間を指定した。
	w.network.on(dm_url, [](const app::OutboundRequest&) { return app::OutboundResponse{429, {{"Retry-After", "42"}}, "{}"}; });
	record_event(alice, "session.new", Json::object());
	app::notify::drain_outbox(n);
	LAPILLI_CHECK_EQ(state("discord"), std::string("1 f Discord rate limited t"));
	LAPILLI_CHECK_EQ(one("SELECT round(extract(epoch FROM next_attempt_at - now()))::int BETWEEN 40 AND 42 FROM notification_outbox WHERE channel = 'discord'"), std::string("t"));
	LAPILLI_CHECK_EQ(app::notify::drain_outbox(n), std::size_t{0}); // まだ時間になっていない
	// 直ってから届く。DM を受け取らない相手は止める。
	w.network.on(dm_url, 403, Json::object());
	w.db.query("UPDATE notification_outbox SET next_attempt_at = now() - interval '1 second'");
	LAPILLI_CHECK_EQ(app::notify::drain_outbox(n), std::size_t{1});
	LAPILLI_CHECK_EQ(state("discord").substr(0, 3), std::string("2 t"));
	LAPILLI_CHECK_EQ(one("SELECT string_agg(channel, ',') FROM login_alert_targets WHERE degraded_at IS NOT NULL"), std::string("discord"));
	// 10 回目の失敗で諦める。途中で落ちて借りたままの行は、期限が過ぎれば別の回が送る。
	w.network.on(dm_url, 500, Json::object());
	record_event(alice, "session.new", Json::object());
	w.db.query("DELETE FROM notification_outbox WHERE channel <> 'discord'");
	w.db.query("UPDATE login_alert_targets SET degraded_at = NULL");
	w.db.query("UPDATE notification_outbox SET attempts = 9, leased_until = now() + interval '5 seconds'");
	LAPILLI_CHECK_EQ(app::notify::drain_outbox(n), std::size_t{0});
	w.db.query("UPDATE notification_outbox SET leased_until = now() - interval '1 second'");
	LAPILLI_CHECK_EQ(app::notify::drain_outbox(n), std::size_t{1});
	LAPILLI_CHECK_EQ(state("discord"), std::string("10 t Discord API 500 t"));
	LAPILLI_CHECK_EQ(one("SELECT count(*) FROM login_alert_targets WHERE degraded_at IS NOT NULL"), std::string("0")); // 一時の失敗では印を付けない
	// 切り替えの前に Node 版が積んだメールの行は、送らずに 1 回で止める。宛先の登録には触らない。
	w.db.query("UPDATE notification_outbox SET channel = 'google', target_ref = 'alice@example.test', attempts = 0, failed_at = NULL, next_attempt_at = now()");
	LAPILLI_CHECK_EQ(app::notify::drain_outbox(n), std::size_t{1});
	LAPILLI_CHECK_EQ(state("google"), std::string("1 t The Google (mail) channel is no longer available t"));
	LAPILLI_CHECK_EQ(one("SELECT count(*) FROM login_alert_targets WHERE channel = 'google' AND removed_at IS NULL AND degraded_at IS NULL"), std::string("1"));
	w.network.clear();
}

LAPILLI_TEST("同時に動く 2 つの配送は同じ行を送らない") {
	auto& w = world();
	const auto n = notifier(w);
	w.db.query("DELETE FROM login_alert_targets");
	add_target(alice, "discord", member_id);
	w.network.on(dm_url, 200, Json{{"id", "555555555555555555"}});
	std::mutex mutex;
	std::size_t delivered = 0;
	w.network.on(dm_message_url, [&](const app::OutboundRequest&) {
		const std::lock_guard lock(mutex);
		++delivered;
		return app::OutboundResponse{200, {}, "{}"};
	});
	w.db.query("DELETE FROM security_events");
	for (int i = 0; i < 30; ++i) {
		w.db.transaction([&](io::Database& tx) { app::record_security_event(tx, alice, "session.new", Json::object()); });
	}
	{
		std::vector<std::jthread> workers;
		for (int i = 0; i < 3; ++i) workers.emplace_back([&] { while (app::notify::drain_outbox(n) > 0) {} });
	}
	LAPILLI_CHECK_EQ(delivered, std::size_t{30});
	LAPILLI_CHECK_EQ(one("SELECT count(*) FROM notification_outbox WHERE delivered_at IS NULL OR attempts <> 1"), std::string("0"));
}

LAPILLI_TEST("審査待ちのまとめは、新しい申請があるときだけ有効な admin に総数を知らせる") {
	auto& w = world();
	w.db.query("DELETE FROM security_events");
	w.db.query("INSERT INTO users (id, login, display_name, role, access_status) VALUES (gen_random_uuid(), 'locked-root', '', 'admin', 'locked')");
	w.db.query("INSERT INTO registration_requests (id, user_id, purpose, state, created_at) VALUES (gen_random_uuid(), $1, 'x', 'open', now() - interval '1 hour')", {alice});
	const auto since = core::now_ms() - 60'000;
	LAPILLI_CHECK_EQ(app::notify::send_access_request_digest(w.db, since), std::size_t{0});
	w.db.query("INSERT INTO registration_requests (id, user_id, purpose, state) VALUES (gen_random_uuid(), $1, 'x', 'open')", {bob});
	LAPILLI_CHECK_EQ(app::notify::send_access_request_digest(w.db, since), std::size_t{1});
	LAPILLI_CHECK_EQ(one("SELECT concat_ws(' ', user_id, kind, severity, detail) FROM security_events"), admin + " access.requests_pending normal {\"count\": 2}");
	w.db.query("DELETE FROM registration_requests");
	w.db.query("DELETE FROM users WHERE login = 'locked-root'");
}

LAPILLI_TEST("Discord の宛先は、届いた確認番号を入れるまで有効にならない") {
	auto& w = world();
	w.network.clear();
	w.db.query("DELETE FROM login_alert_targets");
	const Json target{{"channel", "discord"}};
	const auto proof_start = [&] {
		// login_alert の proof は module ではなく login_alert.manage に結び付く。
		const std::string session = "session-" + bob;
		w.command(bob, "login_alert", "list", Json::object());
		const auto proof = app::issue_action_proof(w.redis, {bob, "ws:" + session, "login_alert.manage", "discord"}).at("proof").get<std::string>();
		return refusal([&] { w.dispatcher->dispatch(bob, session, "login_alert", "start", target, proof); });
	};
	LAPILLI_CHECK_EQ(refusal([&] { w.command(bob, "login_alert", "start", target); }), std::string("403 Action authentication required"));
	LAPILLI_CHECK_EQ(proof_start(), std::string("409 Link your Discord account first"));
	w.db.query("UPDATE users SET discord_id = $2 WHERE id = $1", {bob, member_id});
	w.network.on(dm_url, 200, Json{{"id", "555555555555555555"}});
	w.network.on(dm_message_url, 403, Json::object());
	LAPILLI_CHECK_EQ(proof_start(), std::string("502 Discord cannot deliver a DM to this user"));
	LAPILLI_CHECK_EQ(one("SELECT count(*) FROM login_alert_targets WHERE removed_at IS NULL"), std::string("0"));
	w.network.on(dm_message_url, 200, Json::object());
	LAPILLI_CHECK_EQ(proof_start(), std::string("ok"));
	const auto body = lapilli::json::parse(w.network.sent().back().body).at("content").get<std::string>();
	const auto code = body.substr(body.find("確認番号: ") + std::string("確認番号: ").size(), 6);
	Json confirm = target;
	confirm["code"] = code;
	LAPILLI_CHECK((w.command(bob, "login_alert", "verify", confirm) == Json{{"verified", true}}));
	LAPILLI_CHECK_EQ(proof_start(), std::string("409 This notification target is already active"));
	w.db.query("DELETE FROM login_alert_targets");
}

LAPILLI_TEST("discord_bot の設定の入力は Node 版と同じに検査し、同じ値を保存する") {
	auto& w = world();
	for (const auto& sample : data().at("updates")) {
		w.db.query("DELETE FROM discord_bot_settings");
		const auto name = lapilli::json::stringify(sample.at("payload")).substr(0, 60) + " ";
		Json view;
		const auto got = refusal([&] { view = save_settings(sample.at("payload")); });
		LAPILLI_CHECK_EQ(name + got, name + (sample.contains("value") ? "ok" : std::to_string(sample.at("status").get<int>()) + " " + sample.at("error").get<std::string>()));
		if (!sample.contains("value") || got != "ok") continue;
		const auto& saved = sample.at("saved");
		for (const char* key : {"enabled", "applicationId", "publicKeyHex", "guildId", "organizationId", "adminChannelId", "approvalWindowDays"}) {
			// organization_id は uuid の列なので小文字で戻る。
			LAPILLI_CHECK_EQ(name + lapilli::json::stringify(view.at(key)), name + lapilli::json::stringify(saved.at(key)));
		}
		LAPILLI_CHECK(view.at("hasBotToken") == !saved.at("botToken").is_null() && view.at("ready") == saved.at("enabled"));
	}
}

LAPILLI_TEST("Bot のトークンは暗号化して保存し、返さず、省略で残し、読めなければ機能を止める") {
	auto& w = world();
	reset();
	const auto view = w.command(admin, "discord_bot", "get", Json::object());
	LAPILLI_CHECK(!lapilli::json::stringify(view).contains("vob-bot"));
	LAPILLI_CHECK_EQ(view.at("interactionsEndpointUrl").get<std::string>(), std::string("https://api.id.example.test/api/discord/vob/interactions"));
	const auto stored = one("SELECT bot_token_enc FROM discord_bot_settings");
	LAPILLI_CHECK(stored.starts_with("v1:") && core::secret_box::decrypt(*w.config.secret_key, stored) == "vob-bot");
	auto kept = bot_settings(Json{{"approvalWindowDays", 3}});
	kept.erase("botToken");
	LAPILLI_CHECK(save_settings(kept).at("ready") == true && one("SELECT bot_token_enc FROM discord_bot_settings") == stored);
	LAPILLI_CHECK_EQ(one("SELECT updated_by_user_id FROM discord_bot_settings"), admin);
	w.db.query("UPDATE discord_bot_settings SET bot_token_enc = $1", {core::secret_box::encrypt(*core::secret_box::decode_key(std::string(32, 'x')), "vob-bot")});
	const auto broken = w.command(admin, "discord_bot", "get", Json::object());
	LAPILLI_CHECK(broken.at("botTokenUnreadable") == true && broken.at("hasBotToken") == true && broken.at("ready") == false);
	LAPILLI_CHECK_EQ(register_command().status, 503);
	// 管理者だけ。変更には操作ごとの確認が要る。
	LAPILLI_CHECK_EQ(refusal([&] { w.command(bob, "discord_bot", "get", Json::object()); }), std::string("403 System admin required"));
	LAPILLI_CHECK_EQ(refusal([&] { w.command(admin, "discord_bot", "update", bot_settings()); }), std::string("403 Action authentication required"));
	LAPILLI_CHECK_EQ(refusal([&] { w.command(admin, "discord_bot", "nope", Json::object()); }), std::string("400 Unknown discord_bot action"));
	LAPILLI_CHECK_EQ(one("SELECT count(*) FROM operation_logs WHERE params::text LIKE '%vob-bot%'"), std::string("0"));
}

LAPILLI_TEST("slash command の登録は Node 版と同じ要求を送る") {
	auto& w = world();
	reset();
	const auto& expected = data().at("registration");
	const auto url = expected.at("url").get<std::string>();
	w.network.on(url, 200, Json::array({Json{{"name", "register"}}, Json{{"name", ""}}, Json::object()}));
	LAPILLI_CHECK((w.command(admin, "discord_bot", "register_commands", Json::object()) == Json{{"registered", Json::array({"register"})}}));
	const auto sent = w.network.sent().back();
	LAPILLI_CHECK(sent.method == "PUT" && sent.url == url && sent.headers.at(0).second == "Bot vob-bot");
	LAPILLI_CHECK_EQ(lapilli::json::stringify(lapilli::json::parse(sent.body)), lapilli::json::stringify(expected.at("body")));
	w.network.on(url, 401, Json::object());
	LAPILLI_CHECK_EQ(refusal([&] { w.command(admin, "discord_bot", "register_commands", Json::object()); }), std::string("502 Discord command registration failed (401)"));
	w.db.query("DELETE FROM discord_bot_settings");
	LAPILLI_CHECK_EQ(refusal([&] { w.command(admin, "discord_bot", "register_commands", Json::object()); }),
	                 std::string("400 先に Application ID・Bot トークン・サーバー ID を保存してください"));
}

LAPILLI_TEST("interaction は Discord の署名と新しい時刻が無ければ何もしない") {
	reset();
	const std::string ping = R"({"type":1})";
	const auto ok = interact(ping);
	LAPILLI_CHECK((ok.status == 200 && ok.body == Json{{"type", 1}}));
	LAPILLI_CHECK_EQ(interact(ping, Json{{"signature", std::string(128, '0')}}).status, 401);
	LAPILLI_CHECK_EQ(interact(ping, Json{{"at", std::to_string(core::now_ms() / 1000 - 400)}}).status, 401);
	LAPILLI_CHECK_EQ(request(http::verb::post, "/api/discord/vob/interactions", {}, ping).status, 401);
	LAPILLI_CHECK_EQ(interact("{").status, 400);
	LAPILLI_CHECK_EQ(interact(std::string(16'385, ' ')).status, 400);
	world().db.query("UPDATE discord_bot_settings SET enabled = false");
	LAPILLI_CHECK_EQ(interact(ping).status, 503);
}

LAPILLI_TEST("/register は最後の 1 本だけが有効なリンクを返し、平文を残さない") {
	auto& w = world();
	reset();
	const auto first = issue(), second = issue();
	LAPILLI_CHECK(first.size() == 43 && first != second);
	LAPILLI_CHECK_EQ(one("SELECT count(*) FROM vob_registration_tokens WHERE revoked_at IS NULL"), std::string("1"));
	LAPILLI_CHECK_EQ(one("SELECT concat_ws(' ', discord_user_id, discord_username, organization_id, requires_approval, expires_at - created_at) FROM vob_registration_tokens "
	                     "WHERE token_hash = $1", {lapilli::crypto::to_hex(lapilli::crypto::sha256_raw(second))}),
	                 member_id + " neko " + organization + " f 00:30:00");
	LAPILLI_CHECK_EQ(notices(2).size(), std::size_t{2});
	joined(1);
	LAPILLI_CHECK(content(register_command()).contains("管理者の許可が出るまで"));
	w.network.on(member_url, 404, Json::object());
	LAPILLI_CHECK(content(register_command()).starts_with("V.O.B のサーバーへの参加を確認できませんでした"));
	w.db.query("UPDATE users SET discord_id = $2 WHERE id = $1", {bob, member_id});
	LAPILLI_CHECK(content(register_command()).starts_with("この Discord アカウントは、すでに"));
	const auto told = notices(5);
	LAPILLI_CHECK(told.size() == 5 && told[2].contains("管理者の許可が要ります") && told[3].contains("参加を確認できなかった") && told[4].contains("すでに Cernere"));
	// 期限から 1 日を過ぎた未使用の行だけを消す。
	w.db.query("UPDATE vob_registration_tokens SET expires_at = now() - interval '25 hours'");
	w.db.query("UPDATE vob_registration_tokens SET consumed_at = now() WHERE requires_approval");
	LAPILLI_CHECK_EQ(app::vob::sweep_tokens(w.db), std::size_t{2});
	LAPILLI_CHECK_EQ(one("SELECT count(*) FROM vob_registration_tokens"), std::string("1"));
}

LAPILLI_TEST("リンクからの登録は 1 回だけ通り、Discord の連携と組織への参加を一度に行う") {
	auto& w = world();
	reset();
	const auto token = issue();
	LAPILLI_CHECK_EQ(sign_up(0, "short").status, 400);
	LAPILLI_CHECK_EQ(sign_up(0, token, Json{{"venueChallengeId", app::random_uuid()}}).status, 400);
	const auto refused = [&](const std::string& t) {
		const auto r = sign_up(0, t);
		return r.status == 422 && r.error() == "vob_token_invalid";
	};
	LAPILLI_CHECK(refused(std::string(43, 'x')));
	w.network.on(member_url, 404, Json::object()); // 発行の後でサーバーを抜けた
	LAPILLI_CHECK(refused(token));
	w.network.on(member_url, 500, Json::object()); // 確かめられない
	LAPILLI_CHECK(refused(token));
	joined(30);
	w.db.query("UPDATE users SET discord_id = $2 WHERE id = $1", {bob, member_id}); // 別の経路で連携した
	LAPILLI_CHECK(refused(token));
	w.db.query("UPDATE users SET discord_id = NULL");
	w.db.query("UPDATE discord_bot_settings SET enabled = false");
	LAPILLI_CHECK(refused(token));
	w.db.query("UPDATE discord_bot_settings SET enabled = true");
	LAPILLI_CHECK_EQ(one("SELECT count(*) FROM vob_registration_tokens WHERE consumed_at IS NOT NULL"), std::string("0"));

	const auto created = sign_up(0, token);
	LAPILLI_CHECK_EQ(created.status, 201);
	const auto& user = created.body.at("user");
	LAPILLI_CHECK(user.at("registrationOrigin") == "discord_vob" && user.at("role") == "general" && user.at("needsProfile") == true);
	const auto id = user.at("id").get<std::string>();
	LAPILLI_CHECK_EQ(one("SELECT concat_ws(' ', discord_id, discord_username, registration_origin, registration_place_id, access_status, access_revision) FROM users WHERE id = $1", {id}),
	                 member_id + " neko discord_vob " + organization + " active 1");
	LAPILLI_CHECK_EQ(one("SELECT role FROM organization_members WHERE organization_id = $1 AND user_id = $2", {organization, id}), std::string("member"));
	LAPILLI_CHECK_EQ(one("SELECT concat_ws(' ', before_status, after_status, reason_code, actor_user_id IS NULL) FROM access_decisions WHERE target_user_id = $1", {id}),
	                 std::string("pending active vob_discord_registration t"));
	LAPILLI_CHECK_EQ(one("SELECT consumed_by_user_id FROM vob_registration_tokens WHERE consumed_at IS NOT NULL"), id);
	LAPILLI_CHECK(refused(token));

	// GLab に見せるのは決めた項目だけ。
	const auto roster = [&](const std::string& client, const std::string& key) {
		const auto t = core::jwt::sign_hs256(Json{{"sub", client}, {"projectKey", key}, {"credentialGeneration", 0}, {"tokenType", "project"}}, w.config.jwt_secret,
		                                     core::now_ms() / 1000, 900);
		return request(http::verb::get, "/api/vob/shared-members", {{"Authorization", "Bearer " + t}});
	};
	const auto shared = roster("glab-client", "glab");
	LAPILLI_CHECK_EQ(shared.status, 200);
	LAPILLI_CHECK_EQ(lapilli::json::stringify(shared.body),
	                 lapilli::json::stringify(Json{{"members", Json::array({Json{{"userId", id}, {"displayName", ""}, {"affiliation", "V.O.B"}, {"discordUsername", "neko"}}})}}));
	LAPILLI_CHECK_EQ(roster("plain-client", "plain").status, 403);
	LAPILLI_CHECK_EQ(request(http::verb::get, "/api/vob/shared-members").status, 401);
	w.db.query("UPDATE discord_bot_settings SET enabled = false");
	LAPILLI_CHECK_EQ(roster("glab-client", "glab").status, 503);
}

LAPILLI_TEST("参加から日が浅い人は許可待ちになり、管理者の許可で組織に入る") {
	auto& w = world();
	reset();
	joined(1);
	const auto token = issue();
	const auto created = sign_up(1, token);
	LAPILLI_CHECK_EQ(created.status, 201);
	const auto id = created.body.at("user").at("id").get<std::string>();
	LAPILLI_CHECK_EQ(one("SELECT concat_ws(' ', discord_id, registration_origin, access_status, access_revision) FROM users WHERE id = $1", {id}), member_id + " discord_vob pending 0");
	LAPILLI_CHECK_EQ(one("SELECT count(*) FROM organization_members WHERE user_id = $1", {id}), std::string("0"));
	LAPILLI_CHECK_EQ(one("SELECT count(*) FROM access_decisions WHERE target_user_id = $1", {id}), std::string("0"));
	const auto told = notices(2);
	LAPILLI_CHECK(told.size() == 2 && told[1].contains("管理者の許可待ちになりました"));
	const Json decision{{"userId", id}, {"decision", "approve"}, {"expectedRevision", 0}, {"reasonCode", "known_member"}};
	const auto listed = w.command(admin, "user_access", "list", Json{{"status", "pending"}});
	bool found = false;
	for (const auto& item : listed.at("items")) {
		if (item.at("userId") == id) found = item.at("vob").at("requiresApproval") == true && item.at("vob").at("approvalWindowDays") == 7;
	}
	LAPILLI_CHECK(found);
	w.command(admin, "user_access", "decide", decision, id);
	LAPILLI_CHECK_EQ(one("SELECT role FROM organization_members WHERE organization_id = $1 AND user_id = $2", {organization, id}), std::string("member"));
}

LAPILLI_TEST("宛先の追加のチェーンは、段ごとの理由を返し、届かなかった宛先を残さない") {
	auto& w = world();
	w.network.clear();
	w.db.query("DELETE FROM login_alert_targets");
	w.db.query("UPDATE users SET discord_id = NULL");
	const Json target{{"channel", "discord"}};
	const auto start = [&](const Json& fields, bool proven = true) {
		const auto token = w.token_for(bob);
		Headers headers{{"Authorization", "Bearer " + token}};
		if (proven) {
			headers.emplace_back("X-Cernere-Action-Proof",
			                     app::issue_action_proof(w.redis, {bob, app::http_action_binding(token), "login_alert.manage", "discord"}).at("proof").get<std::string>());
		}
		return ChainCall{"/api/login-alert/start", headers}.begin(fields);
	};
	LAPILLI_CHECK_EQ(start(target, false).status, 403);
	LAPILLI_CHECK_EQ(start(Json{{"channel", "google"}}).status, 403); // 証明の宛先と違う
	LAPILLI_CHECK_EQ(stages(start(target)), std::string("target failed not-linked, dm skipped, activate skipped"));
	w.db.query("UPDATE users SET discord_id = $2 WHERE id = $1", {bob, member_id});
	w.network.on(dm_url, 200, Json{{"id", "555555555555555555"}});
	w.network.on(dm_message_url, 429, Json::object());
	LAPILLI_CHECK_EQ(stages(start(target)), std::string("target succeeded, dm-open succeeded, dm-send failed rate-limited, dm failed child-failed, activate skipped"));
	LAPILLI_CHECK_EQ(one("SELECT count(*) FROM login_alert_targets WHERE removed_at IS NULL"), std::string("0"));
	w.network.on(dm_message_url, 200, Json::object());
	const auto sent = start(target);
	LAPILLI_CHECK((sent.body.at("chainState") == "succeeded" && sent.body.at("data") == Json{{"sent", true}}));
	LAPILLI_CHECK_EQ(one("SELECT count(*) FROM login_alert_targets WHERE removed_at IS NULL AND verification_digest IS NOT NULL"), std::string("1"));
	const auto text = lapilli::json::parse(w.network.sent().back().body).at("content").get<std::string>();
	const auto code = text.substr(text.find("確認番号: ") + std::string("確認番号: ").size(), 6);
	LAPILLI_CHECK(!lapilli::json::stringify(sent.body).contains(code)); // 番号は、宛先にだけ届く
	w.db.query("DELETE FROM login_alert_targets");
}

LAPILLI_TEST("コマンドの登録のチェーンは管理者だけが始められ、登録した名前か、止まった段を返す") {
	auto& w = world();
	reset();
	const auto start = [&w](const std::string& user, const Json& fields = Json::object()) {
		return ChainCall{"/api/discord-bot/register-commands", {{"Authorization", "Bearer " + w.token_for(user)}}}.begin(fields);
	};
	LAPILLI_CHECK_EQ(chain_error(start(alice)), std::string("403 FORBIDDEN"));
	LAPILLI_CHECK_EQ(chain_error(start(admin, Json{{"guildId", guild}})), std::string("400 INVALID_REQUEST"));
	const auto url = data().at("registration").at("url").get<std::string>();
	w.network.on(url, 200, Json::array({Json{{"name", "register"}}}));
	const auto done = start(admin);
	LAPILLI_CHECK((done.body.at("data") == Json{{"registered", Json::array({"register"})}}));
	w.network.on(url, 401, Json::object());
	LAPILLI_CHECK_EQ(stages(start(admin)), std::string("settings succeeded, put failed refused"));
	w.db.query("DELETE FROM discord_bot_settings");
	LAPILLI_CHECK_EQ(stages(start(admin)), std::string("settings failed not-configured, put skipped"));
}

LAPILLI_TEST("登録リンクからの新規登録のチェーンは、始めた画面だけが結果を読め、資格情報を記録に残さない") {
	auto& w = world();
	reset();
	w.db.query("DELETE FROM passkeys"); // 用意した応答を、もう一度使う
	const auto token = issue();
	const auto guest = [] { return ChainCall{"/api/passkey-signup/finish", {{"X-Cernere-Chain-Key", lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32))}}}; };
	auto stranger = signup_fields(0, token);
	stranger["signupId"] = app::random_uuid(); // begin を通っていない
	LAPILLI_CHECK_EQ(chain_error(guest().begin(stranger)), std::string("400 INVALID_REQUEST"));
	LAPILLI_CHECK_EQ(chain_error(ChainCall{"/api/passkey-signup/finish", {}}.begin(signup_fields(0, token))), std::string("401 UNAUTHENTICATED"));
	LAPILLI_CHECK_EQ(chain_error(ChainCall{"/api/passkey-signup/finish", {{"X-Cernere-Chain-Key", "short"}}}.begin(signup_fields(0, token))), std::string("401 UNAUTHENTICATED"));
	LAPILLI_CHECK_EQ(chain_error(ChainCall{"/api/passkey-signup/finish", {{"Authorization", "Bearer " + w.token_for(bob)}}}.begin(signup_fields(0, token))),
	                 std::string("401 CHAIN_UNAUTHENTICATED"));
	LAPILLI_CHECK_EQ(stages(guest().begin(signup_fields(0, std::string(43, 'x')))), std::string("link-check failed link-invalid, membership skipped, account skipped"));
	w.network.on(member_url, 404, Json::object());
	LAPILLI_CHECK_EQ(stages(guest().begin(signup_fields(0, token))), std::string("link-check succeeded, membership failed not-member, account skipped"));
	w.network.on(member_url, 500, Json::object());
	LAPILLI_CHECK_EQ(stages(guest().begin(signup_fields(0, token))), std::string("link-check succeeded, membership failed membership-unknown, account skipped"));
	joined(30);
	auto broken = signup_fields(0, token);
	broken["response"]["response"]["clientDataJSON"] = "e30";
	LAPILLI_CHECK_EQ(stages(guest().begin(broken)), std::string("link-check succeeded, membership succeeded, account failed registration-invalid"));

	const auto mine = guest();
	const auto created = mine.begin(signup_fields(0, token));
	LAPILLI_CHECK_EQ(created.body.at("chainState"), Json("succeeded"));
	const auto& session = created.body.at("data");
	LAPILLI_CHECK(session.at("user").at("registrationOrigin") == "discord_vob" && !session.at("refreshToken").get<std::string>().empty());
	LAPILLI_CHECK_EQ(one("SELECT access_status FROM users WHERE id = $1", {session.at("user").at("id").get<std::string>()}), std::string("active"));
	LAPILLI_CHECK(mine.read().body.at("data") == session); // 応答が届かなかったときに、受け取り直せる
	auto other = guest();
	other.chain = mine.chain;
	LAPILLI_CHECK_EQ(chain_error(other.read()), std::string("404 CHAIN_NOT_FOUND"));
	const auto retried = signup_fields(0, std::string(43, 'x')); // 1 回の begin から、いくつも始められない
	for (int i = 0; i < 5; ++i) LAPILLI_CHECK_EQ(guest().begin(retried).status, 200);
	LAPILLI_CHECK_EQ(chain_error(guest().begin(retried)), std::string("429 RATE_LIMITED"));
	const auto kept = one("SELECT string_agg(record::text, ' ') FROM process_chains");
	LAPILLI_CHECK(kept.contains("passkey-signup") && !kept.contains(session.at("refreshToken").get<std::string>()) && !kept.contains(session.at("accessToken").get<std::string>()));
}

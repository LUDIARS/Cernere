// Domain: login-notification
// ログイン通知と V.O.B (Discord) の登録の、DB に触れない部分。正解は Node 版の値 (tests/notify_vob_samples.mjs)。

#include <condition_variable>

#include "app/notify.hpp"
#include "app/vob.hpp"
#include "core/time.hpp"
#include "external_fixture.hpp"
#include "lapilli/test/check.hpp"
#include "sample_data.hpp"

using namespace cr;
using test::Json;

namespace {

const Json& data() {
	static const Json parsed = cr::test::sample_data("notify_vob_samples.json");
	return parsed;
}

std::string dump(const Json& value) { return lapilli::json::stringify(value); }
Json text(const app::vob::MaybeText& value) { return value ? Json(*value) : Json(nullptr); }
Json time(app::vob::MaybeTime value) { return value ? Json(core::to_iso8601(*value)) : Json(nullptr); }
app::vob::MaybeText maybe_text(const Json& value) { return value.is_null() ? app::vob::MaybeText() : value.get<std::string>(); }
app::vob::MaybeTime maybe_time(const Json& value) { return value.is_null() ? app::vob::MaybeTime() : value.get<std::int64_t>(); }

/** 決めた応答を順に返し、送った要求を Node 版の記録と同じ形で残す。 */
struct Script {
	const Json& replies;
	Json sent = Json::array();
	app::Outbound outbound() {
		return [this](const app::OutboundRequest& request) {
			const auto& reply = replies.at(sent.size());
			Json authorization;
			for (const auto& [name, value] : request.headers) {
				if (name == "Authorization") authorization = value;
			}
			sent.push_back(Json{{"method", request.method}, {"url", request.url}, {"authorization", authorization},
			                    {"body", request.body.empty() ? Json(nullptr) : lapilli::json::parse(request.body)}});
			app::OutboundResponse out;
			out.status = reply.at(0).get<int>();
			out.body = dump(reply.at(1));
			if (reply.size() > 2) {
				for (const auto& [name, value] : reply.at(2).items()) out.headers.emplace_back(name, value.get<std::string>());
			}
			return out;
		};
	}
};

app::vob::Settings settings_from(const Json& input) {
	app::vob::Settings s;
	s.enabled = input.at("enabled").get<bool>();
	s.application_id = maybe_text(input.at("applicationId"));
	s.public_key_hex = maybe_text(input.at("publicKeyHex"));
	s.bot_token = maybe_text(input.at("botToken"));
	s.guild_id = maybe_text(input.at("guildId"));
	s.organization_id = maybe_text(input.at("organizationId"));
	s.admin_channel_id = maybe_text(input.at("adminChannelId"));
	const auto& days = input.at("approvalWindowDays");
	s.approval_window_days = days.is_null() ? std::nullopt : std::optional<int>(days.get<int>());
	return s;
}

Json config_json(const std::optional<app::vob::VobConfig>& c) {
	if (!c) return nullptr;
	return Json{{"applicationId", c->application_id}, {"publicKeyHex", c->public_key_hex}, {"botToken", c->bot_token}, {"guildId", c->guild_id},
	            {"organizationId", c->organization_id}, {"adminChannelId", text(c->admin_channel_id)}, {"approvalWindowDays", c->approval_window_days},
	            {"frontendUrl", c->frontend_url}};
}

app::vob::VobConfig vob_config() {
	auto settings = settings_from([] {
		Json input = data().at("config");
		input["enabled"] = true;
		return input;
	}());
	return app::vob::parse_config(settings, data().at("config").at("frontendUrl").get<std::string>()).value();
}

} // namespace

LAPILLI_TEST("Discord への通知の文面は、出来事ごとに Node 版と同じ") {
	const auto now = data().at("now").get<std::int64_t>();
	for (const auto& sample : data().at("messages")) {
		if (!sample.at("discord").get<bool>()) continue; // メールの文面。C++ 版は送らない
		const app::notify::Event event{"0f3c2a10-1111-4222-8333-944445555666", sample.at("kind").get<std::string>(), "normal", sample.at("detail"), now + 7};
		std::string got;
		try {
			got = app::notify::render_alert(event, data().at("frontendUrl").get<std::string>());
		} catch (const std::exception& e) {
			got = e.what();
		}
		LAPILLI_CHECK_EQ(got, sample.contains("value") ? sample.at("value").at("body").get<std::string>() : sample.at("error").get<std::string>());
	}
	LAPILLI_CHECK_EQ(app::notify::render_verification("012345"), data().at("verification").at("body").get<std::string>());
}

LAPILLI_TEST("失敗の後の待ち時間は Node 版と同じ") {
	for (const auto& sample : data().at("backoff")) {
		LAPILLI_CHECK_EQ(app::notify::backoff_ms(sample.at("attempts").get<int>(), sample.at("random").get<double>()), sample.at("value").get<std::int64_t>());
	}
}

LAPILLI_TEST("Discord の DM は Node 版と同じ要求を送り、失敗を同じに分ける") {
	app::Config config;
	config.discord_alert_bot_token = "alert-bot";
	for (const auto& sample : data().at("dms")) {
		Script script{sample.at("replies")};
		Json failure;
		try {
			app::notify::send_discord_dm(config, script.outbound(), "987654321098765432", sample.at("text").get<std::string>());
		} catch (const app::notify::DeliveryError& e) {
			failure = Json{{"message", e.what()}, {"permanent", e.permanent}, {"retryAfterMs", e.retry_after_ms}};
		}
		LAPILLI_CHECK_EQ(dump(failure), dump(sample.at("failure")));
		LAPILLI_CHECK_EQ(dump(script.sent), dump(sample.at("sent")));
	}
	// 応答の id を URL に入れるのは Discord の ID の形のときだけ。
	const Json forged = Json::parse(R"([[200, {"id": "1/../../users/@me"}]])");
	Script script{forged};
	bool refused = false;
	try {
		app::notify::send_discord_dm(config, script.outbound(), "1", "x");
	} catch (const app::notify::DeliveryError& e) {
		refused = !e.permanent;
	}
	LAPILLI_CHECK(refused && script.sent.size() == 1);
	config.discord_alert_bot_token.clear();
	try {
		app::notify::send_discord_dm(config, script.outbound(), "1", "x");
		refused = false;
	} catch (const app::notify::DeliveryError& e) {
		refused = e.permanent;
	}
	LAPILLI_CHECK(refused && script.sent.size() == 1);
}

LAPILLI_TEST("V.O.B の設定・許可の要否・署名の判定は Node 版と同じ") {
	for (const auto& sample : data().at("configs")) {
		LAPILLI_CHECK_EQ(dump(config_json(app::vob::parse_config(settings_from(sample.at("input")), " https://id.example// "))), dump(sample.at("value")));
	}
	const auto now = data().at("now").get<std::int64_t>();
	for (const auto& sample : data().at("approvals")) {
		LAPILLI_CHECK_EQ(app::vob::requires_approval(maybe_time(sample.at("joined")), now, sample.at("days").get<int>()), sample.at("value").get<bool>());
	}
	for (const auto& sample : data().at("signatures")) {
		const auto& in = sample.at("input");
		const auto field = [&in](const char* key) { return in.at(key).get<std::string>(); };
		const bool got = app::vob::verify_signature(field("publicKeyHex"), field("signatureHex"), field("timestamp"), field("rawBody"), in.at("nowSec").get<std::int64_t>());
		LAPILLI_CHECK_EQ(sample.at("name").get<std::string>() + (got ? " 通す" : " 断る"), sample.at("name").get<std::string>() + (sample.at("value") == true ? " 通す" : " 断る"));
	}
}

LAPILLI_TEST("管理者への知らせは、他人が決めた名前を無害化して Node 版と同じ文面にする") {
	for (const auto& sample : data().at("sanitized")) {
		LAPILLI_CHECK_EQ(app::vob::sanitize_for_notice(sample.at("name").get<std::string>()), sample.at("value").get<std::string>());
	}
	for (const auto& sample : data().at("noticeTexts")) {
		LAPILLI_CHECK_EQ(app::vob::format_notice({sample.at("result").get<std::string>(), sample.at("discordUserId").get<std::string>(), maybe_text(sample.at("discordUsername")),
		                                          maybe_time(sample.at("joined")), maybe_time(sample.at("expires"))}),
		                 sample.at("value").get<std::string>());
	}
}

LAPILLI_TEST("サーバーの参加の確認は、確かめられないときに参加済みとみなさない") {
	const auto config = vob_config();
	for (const auto& sample : data().at("members")) {
		const Json replies = Json::array({Json::array({sample.at("http"), sample.at("reply")})});
		Script script{replies};
		Json got;
		try {
			const auto member = app::vob::fetch_member(script.outbound(), config, sample.at("user").get<std::string>());
			got = member ? Json{{"discordUserId", member->discord_user_id}, {"username", text(member->username)}, {"joinedAt", time(member->joined_at)}} : Json(nullptr);
		} catch (const std::exception& e) {
			got = e.what();
		}
		LAPILLI_CHECK_EQ(dump(got), dump(sample.contains("value") ? sample.at("value") : sample.at("error")));
		LAPILLI_CHECK_EQ(dump(script.sent), dump(sample.at("sent")));
	}
}

LAPILLI_TEST("サーバーの参加の確認は、Discord が答えを待つ 3 秒の手前で諦める") {
	int timeout_ms = 0;
	const app::Outbound fetch = [&timeout_ms](const app::OutboundRequest& request) {
		timeout_ms = request.timeout_ms;
		return app::OutboundResponse{404, {}, "{}"};
	};
	LAPILLI_CHECK(!app::vob::fetch_member(fetch, vob_config(), "123456789012345678"));
	LAPILLI_CHECK(timeout_ms > 0 && timeout_ms < 3000);
}

LAPILLI_TEST("/register への応答・トークンの中身・知らせは Node 版と同じ") {
	const auto now = data().at("now").get<std::int64_t>();
	for (const auto& sample : data().at("interactions")) {
		const auto& state = sample.at("state");
		const auto flag = [&state](const char* key) { return state.value(key, false); };
		auto config = vob_config();
		config.approval_window_days = state.value("days", 7);
		Json issued, notices = Json::array();
		const app::vob::InteractionDeps deps{
		    config, now, [&](const std::string&) { return flag("linked"); },
		    [&](const std::string& user) -> std::optional<app::vob::Member> {
			    if (flag("memberError")) throw std::runtime_error("down");
			    if (state.contains("member")) return std::nullopt;
			    return app::vob::Member{user, state.contains("username") ? maybe_text(state.at("username")) : "neko-api",
			                            state.contains("joined") ? maybe_time(state.at("joined")) : now - 30LL * 86'400'000};
		    },
		    [&](const app::vob::TokenRequest& r) {
			    if (flag("issueError")) throw std::runtime_error("down");
			    issued = Json{{"discordUserId", r.discord_user_id}, {"discordUsername", text(r.discord_username)}, {"guildJoinedAt", time(r.guild_joined_at)},
			                  {"organizationId", r.organization_id}, {"requiresApproval", r.requires_approval}};
			    return app::vob::IssuedToken{std::string(43, 'T'), now + state.value("ttl", std::int64_t{1'800'000})};
		    },
		    [&](const app::vob::Notice& n) {
			    notices.push_back(Json{{"result", n.result}, {"discordUserId", n.discord_user_id}, {"discordUsername", text(n.discord_username)},
			                           {"guildJoinedAt", time(n.guild_joined_at)}, {"tokenExpiresAt", time(n.token_expires_at)}});
			    if (flag("notifyError")) throw std::runtime_error("down");
		    }};
		const auto name = sample.at("name").get<std::string>() + " ";
		LAPILLI_CHECK_EQ(name + dump(app::vob::handle_interaction(sample.at("input"), deps)), name + dump(sample.at("reply")));
		LAPILLI_CHECK_EQ(name + dump(issued), name + dump(sample.at("issued")));
		LAPILLI_CHECK_EQ(name + dump(notices), name + dump(sample.at("notices")));
	}
}

LAPILLI_TEST("定期の仕事と送信の列は、失敗しても続き、止めるとすぐ終わる") {
	std::mutex mutex;
	std::condition_variable changed;
	int ran = 0;
	const auto count = [&] {
		{
			const std::lock_guard lock(mutex);
			++ran;
		}
		changed.notify_all();
		throw std::runtime_error("失敗しても次へ進む");
	};
	const auto wait_for = [&](int target) {
		std::unique_lock lock(mutex);
		return changed.wait_for(lock, std::chrono::seconds(10), [&] { return ran >= target; });
	};
	{
		const app::Periodic periodic("test", std::chrono::milliseconds(1), count);
		LAPILLI_CHECK(wait_for(3));
	}
	ran = 0;
	{
		const app::Periodic never("test", std::chrono::hours(1), count);
	}
	LAPILLI_CHECK_EQ(ran, 0);
	app::Background background;
	LAPILLI_CHECK(background.post(count) && background.post(count));
	LAPILLI_CHECK(wait_for(2));
}

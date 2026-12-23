#include "app/notify.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <random>
#include <utility>

#include "app/command_util.hpp"
#include "app/dispatch.hpp"
#include "app/security_event.hpp"
#include "app/session_registry.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"

namespace cr::app::notify {

namespace {

using Pair = std::pair<std::string_view, std::string_view>;

constexpr auto headlines = std::to_array<Pair>({
    {"session.new", "新しいログインがありました"},
    {"passkey.pairing_requested", "別の端末からパスキー追加の要求がありました"},
    {"passkey.added", "パスキーが追加されました"},
    {"passkey.removed", "パスキーが削除されました"},
    {"recovery.requested", "リカバリー QR が使われました"},
    {"recovery.cancelled", "保留中の回復を取り消しました"},
    {"recovery.completed", "リカバリー QR による回復が完了しました"},
    {"recovery.code_reissued", "リカバリー QR を作り直しました"},
    {"recovery.operator", "運用者による回復が行われました"},
    {"session.revoke_all", "すべての端末からログアウトしました"},
    {"alert_target.added", "ログイン通知の宛先が追加されました"},
    {"alert_target.removed", "ログイン通知の宛先が外されました"},
    {"access.approved", "Cernere の利用が許可されました"},
    {"access.rejected", "Cernere の利用申請は承認されませんでした"},
    {"access.locked", "アカウントが停止されました"},
    {"access.unlocked", "アカウントの停止が解除されました"},
    {"access.requests_pending", "利用申請が審査を待っています"},
    {"federation.joined", "新しい端末がアカウントに連携しました"},
    {"federation.left", "アカウントの連携から端末が外れました"},
    {"federation.primary_changed", "連携の主のアカウントが切り替わりました"},
});

constexpr auto guidance = std::to_array<Pair>({
    {"recovery.requested", "心当たりがなければ、今お使いの端末でログインし、保留中の回復を取り消してください。期限までに取り消さないと、他の端末のパスキーはすべて使えなくなります。"},
    {"passkey.pairing_requested", "心当たりがなければ、元の端末で承認せずに拒否してください。"},
    {"passkey.added", "心当たりがなければ、すぐにログインして追加されたパスキーを削除してください。"},
    {"session.new", "心当たりがなければ、ログインして該当する端末を失効させてください。"},
    {"federation.joined", "心当たりがなければ、設定の「アカウントの連携」から該当する端末を外してください。"},
});

template <std::size_t N>
std::string_view find(const std::array<Pair, N>& table, std::string_view kind) {
	const auto it = std::find_if(table.begin(), table.end(), [kind](const Pair& entry) { return entry.first == kind; });
	return it == table.end() ? std::string_view{} : it->second;
}

std::string format_time(std::int64_t ms) {
	auto jst = core::to_iso8601(ms + 9 * 60 * 60 * 1000).substr(0, 16);
	jst[10] = ' ';
	return jst + " JST (" + core::to_iso8601(ms) + ")";
}

std::string security_page_url(const std::string& frontend_url) {
	const auto url = lapilli::url::parse(frontend_url);
	if (!url) throw std::runtime_error("FRONTEND_URL is not a valid URL");
	return url->origin() + "/security";
}

/** 空でない文字列の項目。無ければ空。 */
std::string text_field(const Json& detail, const char* key) {
	const auto* value = cmd::field(detail, key);
	return value != nullptr && value->is_string() ? value->get<std::string>() : std::string();
}

/** Discord の Retry-After (秒) をミリ秒に。1 秒より短くはせず、読めない値は 0 (通常の待ち時間を使う)。 */
std::int64_t retry_after_ms(const std::string& header) {
	if (header.empty()) return 5000;
	const auto text = lapilli::text::js_trim(header);
	char* end = nullptr;
	const double seconds = std::strtod(text.c_str(), &end);
	if (text.empty() || *end != '\0' || !std::isfinite(seconds)) return 0;
	return static_cast<std::int64_t>(std::clamp(seconds, 1.0, 86'400.0) * 1000);
}

Json call_discord(const Config& config, const Outbound& fetch, const std::string& path, const Json& body) {
	OutboundRequest request;
	request.method = "POST";
	request.url = "https://discord.com/api/v10" + path;
	request.headers = {{"Authorization", "Bot " + config.discord_alert_bot_token}, {"Content-Type", "application/json"}};
	request.body = lapilli::json::stringify(body);
	const auto res = fetch(request);
	if (res.status == 429) throw DeliveryError("Discord rate limited", false, retry_after_ms(res.header("retry-after")));
	// 50007 (DM を受け取らない設定) など。宛先側の設定なので再試行しない。
	if (res.status == 403 || res.status == 404) throw DeliveryError("Discord cannot deliver a DM to this user", true);
	if (!res.ok()) throw DeliveryError("Discord API " + std::to_string(res.status), res.status >= 400 && res.status < 500);
	return res.json().value_or(Json());
}

void send_mail(const Notifier& n, const std::string& to, const Message& message) {
	if (!n.mail) throw std::runtime_error("Mail delivery is not configured");
	n.mail({to, message.subject, message.body});
}

void deliver(const Notifier& n, const std::string& channel, const std::string& target, const Event& event) {
	if (channel == "relay") {
		// 接続中のセッションが無ければ何もしない (外部の宛先へは別の行で届く)。
		if (n.registry == nullptr) return;
		n.registry->send_to_user(target, Json{{"type", "event"},
		                                      {"event", "security_alert"},
		                                      {"payload", Json{{"id", event.id},
		                                                       {"kind", event.kind},
		                                                       {"severity", event.severity},
		                                                       {"detail", event.detail},
		                                                       {"createdAt", core::to_iso8601(event.created_at)},
		                                                       {"securityUrl", security_page_url(n.config.frontend_url)}}}});
	} else if (channel == "discord") {
		send_discord_dm(n.config, n.fetch, target, render_alert(event, n.config.frontend_url, true).body);
	} else if (channel == "google") {
		send_mail(n, target, render_alert(event, n.config.frontend_url, false));
	} else {
		throw std::runtime_error("Unknown alert channel: " + channel);
	}
}

double random_unit() {
	static thread_local std::mt19937_64 engine{std::random_device{}()};
	return std::uniform_real_distribution<double>(0.0, 1.0)(engine);
}

constexpr int max_attempts = 10;

void deliver_leased(const Notifier& n, const io::PgRows& rows, std::size_t i) {
	const auto id = *rows.at(i, "id"), channel = *rows.at(i, "channel"), target = *rows.at(i, "target_ref");
	const int attempts = std::stoi(*rows.at(i, "attempts"));
	std::string error;
	bool permanent = false;
	std::int64_t wait = 0;
	try {
		Json detail = cmd::parse_jsonb(rows.at(i, "detail"));
		if (detail.is_null()) detail = Json::object();
		deliver(n, channel, target,
		        {*rows.at(i, "event_id"), *rows.at(i, "kind"), *rows.at(i, "severity"), std::move(detail),
		         core::parse_iso8601(*rows.at(i, "created_at")).value()});
		n.db.query("UPDATE notification_outbox SET delivered_at = now(), leased_until = NULL, last_error = NULL WHERE id = $1", {id});
		return;
	} catch (const DeliveryError& e) {
		error = e.what();
		permanent = e.permanent;
		wait = e.retry_after_ms;
	} catch (const std::exception& e) {
		error = e.what();
	}
	if (permanent && (channel == "discord" || channel == "google")) {
		// 画面に「届いていない」を出す。
		n.db.query("UPDATE login_alert_targets SET degraded_at = now() WHERE channel = $1 AND address = $2 AND removed_at IS NULL", {channel, target});
	}
	const bool failed = permanent || attempts >= max_attempts;
	if (wait <= 0) wait = backoff_ms(attempts, random_unit());
	n.db.query("UPDATE notification_outbox SET leased_until = NULL, last_error = $2, failed_at = CASE WHEN $3::boolean THEN now() ELSE failed_at END, "
	           "next_attempt_at = CASE WHEN $3::boolean THEN next_attempt_at ELSE now() + $4::bigint * interval '1 millisecond' END WHERE id = $1",
	           {id, lapilli::text::js_slice(lapilli::text::sanitize_utf8(error), 0, 500), std::string(failed ? "true" : "false"), std::to_string(wait)});
}

// ── 宛先の追加 (notify/alert-targets.ts の startAlertTarget) ──

Json start_target(CommandContext& ctx, const Json& payload, const Notifier& n) {
	const auto* requested = cmd::field(payload, "channel");
	if (payload.size() != 1 || requested == nullptr || (*requested != "google" && *requested != "discord")) {
		throw AppError(400, "channel must be discord or google");
	}
	const auto channel = requested->get<std::string>();
	const bool discord = channel == "discord";
	const std::string column = discord ? "discord_id" : "google_verified_email";
	const auto id = random_uuid();
	const auto code = verification_code();
	std::string address;
	ctx.db.transaction([&](io::Database& tx) {
		const auto user = tx.query("SELECT " + column + " FROM users WHERE id = $1 FOR UPDATE", {ctx.user_id});
		if (user.empty()) throw AppError(401, "User not found");
		address = user.rows.front()[0].value_or("");
		if (address.empty()) throw AppError(409, std::string("Link your ") + (discord ? "Discord" : "Google") + " account first");
		const auto rows = tx.query("SELECT id, verified_at, address FROM login_alert_targets WHERE user_id = $1 AND channel = $2 AND removed_at IS NULL FOR UPDATE",
		                           {ctx.user_id, channel});
		if (!rows.empty()) {
			const auto& r = rows.rows.front();
			if (r[1] && r[2] == address) throw AppError(409, "This notification target is already active");
			tx.query("UPDATE login_alert_targets SET removed_at = now() WHERE id = $1", {r[0]});
		}
		// 番号の照合に使う値は、相手がこの宛先への送信を受け付けてから書く。
		tx.query("INSERT INTO login_alert_targets(id, user_id, channel, address, verification_expires_at) VALUES ($1, $2, $3, $4, now() + interval '10 minutes')",
		         {id, ctx.user_id, channel, address});
	});
	const auto message = render_verification(code);
	std::string failure;
	try {
		if (discord) {
			send_discord_dm(n.config, n.fetch, address, message.body);
		} else {
			send_mail(n, address, message);
		}
	} catch (const DeliveryError& e) {
		failure = e.what();
	} catch (const std::exception&) {
		failure = "The confirmation message could not be delivered";
	}
	if (!failure.empty()) {
		// 届かない宛先を「設定済み」に見せない。
		ctx.db.query("UPDATE login_alert_targets SET removed_at = now() WHERE id = $1 AND removed_at IS NULL", {id});
		throw AppError(502, failure, "alert_target_unreachable");
	}
	const auto digest = lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(id + ":" + code));
	const auto updated = ctx.db.query("UPDATE login_alert_targets t SET verification_digest = $2 FROM users u WHERE t.id = $1 AND t.user_id = $3 AND u.id = t.user_id "
	                                  "AND u." + column + " = t.address AND t.removed_at IS NULL AND t.verified_at IS NULL "
	                                  "AND t.verification_expires_at > clock_timestamp() RETURNING t.id",
	                                  {id, digest, ctx.user_id});
	if (updated.empty()) throw AppError(409, "Notification target changed; start again");
	return Json{{"sent", true}};
}

} // namespace

std::string escape_discord(std::string_view text) {
	std::string out;
	for (const char c : text) {
		if (std::string_view("\\*_`~|>@#:<").contains(c)) out += '\\';
		out += c;
	}
	return out;
}

std::int64_t backoff_ms(int attempts, double random) {
	const double delay = std::min(3'600'000.0, 30'000.0 * std::pow(2.0, std::max(0, attempts - 1)));
	return static_cast<std::int64_t>(std::floor(delay * (0.5 + random / 2) + 0.5));
}

Message render_alert(const Event& event, const std::string& frontend_url, bool discord) {
	const std::string headline(find(headlines, event.kind));
	const auto escape = [discord](const std::string& value) { return discord ? escape_discord(value) : value; };
	std::string body = "Cernere: " + headline + "\n\n日時: " + format_time(event.created_at);
	if (const auto device = text_field(event.detail, "device"); !device.empty()) body += "\n端末: " + escape(device);
	if (const auto country = text_field(event.detail, "country"); !country.empty()) body += "\n地域: " + escape(country);
	if (const auto channel = text_field(event.detail, "channel"); !channel.empty()) body += channel == "discord" ? "\n宛先: Discord" : "\n宛先: Google";
	if (const auto* count = cmd::field(event.detail, "count"); count != nullptr && count->is_number()) body += "\n件数: " + lapilli::json::stringify(*count);
	if (const auto eligible = text_field(event.detail, "eligibleAt"); !eligible.empty()) {
		const auto at = core::parse_iso8601(eligible);
		if (!at) throw std::runtime_error("Invalid time value");
		body += "\n回復が確定する時刻: " + format_time(*at);
	}
	if (const auto advice = find(guidance, event.kind); !advice.empty()) body += "\n\n" + std::string(advice);
	body += "\n\n確認: " + security_page_url(frontend_url) + " (パスキーでのログインが必要です)\nイベント番号: " + event.id.substr(0, 8) +
	        "\n\nCernere はログインリンクを送らず、DM やメールでパスキーや QR を尋ねることはありません。";
	return {"[Cernere] " + headline, std::move(body)};
}

Message render_verification(const std::string& code) {
	return {"[Cernere] ログイン通知の確認番号",
	        "Cernere のログイン通知をこの宛先に設定しようとしています。\n\n確認番号: " + code +
	            "\n\nCernere の設定画面にこの番号を入力すると、通知が届くようになります (10 分で無効になります)。"
	            "\n心当たりがなければ、このメッセージは無視してください。"};
}

void send_discord_dm(const Config& config, const Outbound& fetch, const std::string& discord_user_id, const std::string& text) {
	if (config.discord_alert_bot_token.empty() || !fetch) throw DeliveryError("Discord notifications are not configured", true);
	const auto opened = call_discord(config, fetch, "/users/@me/channels", Json{{"recipient_id", discord_user_id}});
	const auto channel = text_field(opened, "id");
	// 応答の id は次の URL に入るので、Discord の ID の形だけを使う。
	if (channel.empty() || channel.size() > 25 || channel.find_first_not_of("0123456789") != std::string::npos) {
		throw DeliveryError("Discord did not open a DM channel", false);
	}
	call_discord(config, fetch, "/channels/" + channel + "/messages",
	             Json{{"content", lapilli::text::js_slice(text, 0, 1900)}, {"allowed_mentions", Json{{"parse", Json::array()}}}});
}

std::size_t drain_outbox(const Notifier& n) {
	const auto rows = n.db.query("UPDATE notification_outbox o SET leased_until = now() + interval '60 seconds', attempts = o.attempts + 1 FROM security_events e "
	                             "WHERE o.event_id = e.id AND o.id IN (SELECT id FROM notification_outbox WHERE delivered_at IS NULL AND failed_at IS NULL "
	                             "AND next_attempt_at <= now() AND (leased_until IS NULL OR leased_until < now()) ORDER BY next_attempt_at LIMIT 20 FOR UPDATE SKIP LOCKED) "
	                             "RETURNING o.id, o.channel, o.target_ref, o.attempts::text AS attempts, e.id AS event_id, e.kind, e.severity, e.detail::text AS detail, " +
	                             cmd::iso("e.created_at") + " AS created_at");
	for (std::size_t i = 0; i < rows.size(); ++i) deliver_leased(n, rows, i);
	return rows.size();
}

std::size_t send_access_request_digest(io::Database& db, std::int64_t since_ms) {
	const auto counts = db.query("SELECT count(*) FILTER (WHERE created_at > $1::timestamptz)::text AS fresh, count(*)::text AS open "
	                             "FROM registration_requests WHERE state = 'open'", {core::to_iso8601(since_ms)});
	if (counts.at(0, "fresh") == "0") return 0;
	const Json detail{{"count", std::stoll(*counts.at(0, "open"))}};
	const auto admins = db.query("SELECT id FROM users WHERE role = 'admin' AND access_status = 'active'");
	for (const auto& admin : admins.rows) {
		db.transaction([&](io::Database& tx) { record_security_event(tx, *admin[0], "access.requests_pending", detail); });
	}
	return admins.size();
}

void register_alert_start(Dispatcher& dispatcher, const Notifier& n) {
	dispatcher.add("login_alert", "start", [n](CommandContext& ctx, const Json& p) { return start_target(ctx, p, n); });
}

} // namespace cr::app::notify

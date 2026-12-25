// Domain: vob-registration
// @implements SPEC-VOB-DISCORD-REGISTRATION
#include "app/vob.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>

#include <openssl/evp.h>

#include "app/auth_code.hpp"
#include "app/command_util.hpp"
#include "core/integer.hpp"
#include "core/log.hpp"
#include "core/openssl_bytes.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"

namespace cr::app::vob {

namespace {

constexpr std::int64_t minute_ms = 60'000;
constexpr std::int64_t day_ms = 24 * 60 * minute_ms;
constexpr std::int64_t token_ttl_ms = 30 * minute_ms;

AppError invalid_token() { return {422, "vob_token_invalid", "vob_token_invalid"}; }
AppError disabled() { return {503, "V.O.B registration is not configured", "vob_disabled"}; }

io::PgValue iso(MaybeTime at) { return at ? io::PgValue(core::to_iso8601(*at)) : io::PgValue(); }

MaybeText text_at(const Json* object, const char* key) {
	const auto* value = object == nullptr ? nullptr : cmd::field(*object, key);
	return value != nullptr && value->is_string() ? MaybeText(value->get<std::string>()) : std::nullopt;
}

bool is_linked(io::Database& db, const std::string& discord_user_id) {
	return !db.query("SELECT id FROM users WHERE discord_id = $1 LIMIT 1", {discord_user_id}).empty();
}

std::string hash_token(const std::string& token) { return lapilli::crypto::to_hex(lapilli::crypto::sha256_raw(token)); }

/** Discord の時刻は小数点以下 6 桁で来る。Date.parse と同じくミリ秒より下は捨てる。 */
MaybeTime parse_time(std::string text) {
	if (text.size() > 20 && text[19] == '.') {
		const auto end = text.find_first_not_of("0123456789", 20);
		if (end == std::string::npos) return std::nullopt;
		text = text.substr(0, 20) + (text.substr(20, end - 20) + "000").substr(0, 3) + text.substr(end);
	}
	return core::parse_iso8601(text);
}

const char* const result_texts[][2] = {
    {"issued", "登録リンクを発行しました"},
    {"issued_needs_approval", "登録リンクを発行しました (サーバー参加から日が浅いため、登録後に管理者の許可が要ります)"},
    {"not_member", "サーバーへの参加を確認できなかったため、発行しませんでした"},
    {"already_linked", "すでに Cernere のアカウントとつながっているため、発行しませんでした"},
    {"pending_signup", "登録が完了し、管理者の許可待ちになりました (Cernere の審査画面で許可してください)"},
};

Json reply(const std::string& content) {
	return Json{{"type", 4}, {"data", Json{{"content", content}, {"flags", 64}, {"allowed_mentions", Json{{"parse", Json::array()}}}}}};
}

} // namespace

bool verify_signature(const std::string& public_key_hex, const std::string& signature_hex, const std::string& timestamp, const std::string& body,
                      std::int64_t now_seconds) {
	const auto signature = lapilli::crypto::from_hex(signature_hex);
	if (signature_hex.size() != 128 || !signature) return false;
	if (timestamp.empty() || timestamp.size() > 12 || timestamp.find_first_not_of("0123456789") != std::string::npos) return false;
	if (std::llabs(now_seconds - core::require_integer<std::int64_t>(timestamp)) > 300) return false;
	const auto raw = lapilli::crypto::from_hex(public_key_hex);
	if (!raw || raw->size() != 32) return false;
	const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, core::openssl_bytes(*raw), raw->size()), EVP_PKEY_free);
	const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
	const std::string signed_text = timestamp + body;
	return key && ctx && EVP_DigestVerifyInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) == 1 &&
	       EVP_DigestVerify(ctx.get(), core::openssl_bytes(*signature), signature->size(), core::openssl_bytes(signed_text), signed_text.size()) == 1;
}

bool requires_approval(MaybeTime guild_joined_at, std::int64_t now, int window_days) {
	if (window_days <= 0) return false;
	// 参加日時が分からないときは、日が浅い側に倒す (自動では許可しない)。
	return !guild_joined_at || now - *guild_joined_at < window_days * day_ms;
}

/** Discord はコマンドの答えを 3 秒しか待たない。文面を返す時間を残して、照会はその手前で諦める。 */
constexpr int member_lookup_timeout_ms = 2000;

std::optional<Member> fetch_member(const Outbound& fetch, const VobConfig& config, const std::string& discord_user_id) {
	if (!is_snowflake(discord_user_id)) return std::nullopt;
	OutboundRequest request;
	request.url = "https://discord.com/api/v10/guilds/" + config.guild_id + "/members/" + discord_user_id;
	request.headers = {{"Authorization", "Bot " + config.bot_token}};
	request.timeout_ms = member_lookup_timeout_ms;
	const auto res = fetch(request);
	if (res.status == 404) return std::nullopt;
	if (!res.ok()) throw std::runtime_error("Discord guild member lookup failed (" + std::to_string(res.status) + ")");
	const auto body = res.json().value_or(Json());
	const auto* user = cmd::field(body, "user");
	if (text_at(user, "id") != discord_user_id) throw std::runtime_error("Discord returned a different member");
	const auto joined = text_at(&body, "joined_at");
	return Member{discord_user_id, text_at(user, "username"), joined ? parse_time(*joined) : std::nullopt};
}

IssuedToken issue_token(io::Database& db, const TokenRequest& request, std::int64_t now) {
	IssuedToken issued{lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32)), now + token_ttl_ms};
	db.transaction([&](io::Database& tx) {
		tx.query("UPDATE vob_registration_tokens SET revoked_at = $2 WHERE discord_user_id = $1 AND consumed_at IS NULL AND revoked_at IS NULL",
		         {request.discord_user_id, iso(now)});
		tx.query("INSERT INTO vob_registration_tokens (id, token_hash, discord_user_id, discord_username, guild_joined_at, organization_id, requires_approval, "
		         "expires_at, created_at) VALUES ($1, $2, $3, $4, $5, $6, $7::boolean, $8, $9)",
		         {random_uuid(), hash_token(issued.token), request.discord_user_id, request.discord_username, iso(request.guild_joined_at), request.organization_id,
		          std::string(request.requires_approval ? "true" : "false"), iso(issued.expires_at), iso(now)});
	});
	return issued;
}

std::size_t sweep_tokens(io::Database& db) {
	return db.query("DELETE FROM vob_registration_tokens WHERE expires_at < now() - interval '1 day' AND consumed_at IS NULL RETURNING id").size();
}

// ── 管理者への知らせ ────────────────────────────────────────

std::string sanitize_for_notice(const std::string& value) {
	// 制御文字・ゼロ幅文字・行の区切りは表示を崩したり mention を隠したりできるので空白にする。
	auto flat = lapilli::text::to_utf16(value);
	for (auto& c : flat) {
		if (c <= 0x1f || c == 0x7f || (c >= 0x200b && c <= 0x200f) || c == 0x2028 || c == 0x2029 || c == 0x2060) c = u' ';
	}
	auto name = lapilli::text::js_trim(lapilli::text::to_utf8(flat));
	if (lapilli::text::js_length(name) > 64) name = lapilli::text::js_slice(name, 0, 64) + "…";
	std::string out;
	for (const char c : name) {
		if (std::string_view("\\`*_~|>#<[]").contains(c)) out += '\\';
		out += c;
		if (c == '@') out += "\u2060"; // @everyone / @here に見えなくする
	}
	return out;
}

std::string format_notice(const Notice& notice) {
	std::string result;
	for (const auto& [name, text] : result_texts) {
		if (notice.result == name) result = text;
	}
	const auto name = notice.discord_username.value_or("");
	std::string out = "【Cernere 登録】" + result + "\nDiscord: " + (name.empty() ? "(不明)" : sanitize_for_notice(name)) + " (ID " + notice.discord_user_id +
	                  ")\nサーバー参加: " + (notice.guild_joined_at ? core::to_iso8601(*notice.guild_joined_at) : "不明");
	if (notice.token_expires_at) out += "\nリンクの期限: " + core::to_iso8601(*notice.token_expires_at);
	return lapilli::text::js_slice(out, 0, 2000);
}

void send_notice(External& external, const VobConfig& config, const Notice& notice) {
	if (!config.admin_channel_id) return;
	OutboundRequest request;
	request.method = "POST";
	request.url = "https://discord.com/api/v10/channels/" + *config.admin_channel_id + "/messages";
	request.headers = {{"Authorization", "Bot " + config.bot_token}, {"Content-Type", "application/json"}};
	request.body = lapilli::json::stringify(Json{{"content", format_notice(notice)}, {"allowed_mentions", Json{{"parse", Json::array()}}}});
	request.timeout_ms = 5000;
	const auto failed = [result = notice.result](const std::string& reason) {
		core::log::error(std::string("[vob] admin notice failed: ") + result + " " + reason);
	};
	const bool queued = external.background.post([fetch = external.fetch, request = std::move(request), failed] {
		try {
			const auto res = fetch(request);
			if (!res.ok()) failed("status=" + std::to_string(res.status));
		} catch (const std::exception&) {
			failed("network");
		}
	});
	if (!queued) failed("queue full");
}

// ── slash command ───────────────────────────────────────────

Json handle_interaction(const Json& body, const InteractionDeps& deps) {
	static const std::string unknown = "このコマンドには対応していません。";
	static const std::string wrong_guild = "このコマンドは V.O.B のサーバーでだけ使えます。";
	const auto* type = cmd::field(body, "type");
	const auto type_is = [type](int value) { return type != nullptr && type->is_number() && *type == value; };
	if (type_is(1)) return Json{{"type", 1}};
	if (!type_is(2)) return reply(unknown);
	const auto command = text_at(cmd::field(body, "data"), "name");
	if (command != "register" && command != "登録") return reply(unknown);
	// DM (guild_id なし) や別のサーバーには発行しない。
	if (text_at(&body, "guild_id") != deps.config.guild_id) return reply(wrong_guild);
	const auto* member = cmd::field(body, "member");
	const auto* user = member == nullptr ? nullptr : cmd::field(*member, "user");
	const auto discord_user_id = text_at(user, "id").value_or("");
	if (discord_user_id.empty()) return reply(wrong_guild);
	const auto username = text_at(user, "username");
	// 知らせの失敗で本人への応答を壊さない。
	const auto notify = [&deps](const Notice& notice) {
		try {
			deps.notify(notice);
		} catch (const std::exception&) {
			core::log::error("[vob] admin notice could not be queued");
		}
	};
	try {
		if (deps.is_linked(discord_user_id)) {
			notify({"already_linked", discord_user_id, username, {}, {}});
			return reply("この Discord アカウントは、すでに Cernere のアカウントとつながっています。ログイン画面からログインしてください。");
		}
		const auto found = deps.fetch_member(discord_user_id);
		if (!found) {
			notify({"not_member", discord_user_id, username, {}, {}});
			return reply("V.O.B のサーバーへの参加を確認できませんでした。参加してからもう一度お試しください。");
		}
		const bool pending = requires_approval(found->joined_at, deps.now, deps.config.approval_window_days);
		const auto name = found->username ? found->username : username;
		const auto issued = deps.issue({discord_user_id, name, found->joined_at, deps.config.organization_id, pending});
		notify({pending ? "issued_needs_approval" : "issued", discord_user_id, name, found->joined_at, issued.expires_at});
		const auto minutes = std::max(1LL, std::llround(static_cast<double>(issued.expires_at - deps.now) / minute_ms));
		return reply("Cernere の登録リンクです (あなたにだけ表示されています)。\n" + deps.config.frontend_url + "/start?vob=" + issued.token + "\n" + std::to_string(minutes) +
		             " 分以内に、1 回だけ使えます。リンクは他の人に渡さないでください。" +
		             (pending ? "\nサーバーに参加してから日が浅いため、登録後は管理者の許可が出るまで Cernere を使えません。許可が出たら使えるようになります。" : ""));
	} catch (const std::exception& error) {
		const char* kind = dynamic_cast<const io::DbError*>(&error) != nullptr ? "database" : "discord";
		core::log::error("[vob] registration link could not be issued: " + std::string(kind));
		return reply("いま登録リンクを発行できません。しばらくしてからもう一度お試しください。");
	}
}

Json interactions(io::Database& db, const Config& config, External* external, const std::string& signature, const std::string& timestamp,
                  const std::string& body) {
	if (body.size() > 16'384) throw AppError(400, "Request body too large");
	const auto vob = load_config(db, config);
	if (!vob || external == nullptr) throw disabled();
	const auto now = core::now_ms();
	if (!verify_signature(vob->public_key_hex, signature, timestamp, body, now / 1000)) throw AppError(401, "invalid request signature");
	const auto parsed = lapilli::json::try_parse(body);
	if (!parsed) throw AppError(400, "Invalid JSON");
	return handle_interaction(*parsed, {*vob, now, [&db](const std::string& id) { return is_linked(db, id); },
	                                    [&](const std::string& id) { return fetch_member(external->fetch, *vob, id); },
	                                    [&](const TokenRequest& request) { return issue_token(db, request, now); },
	                                    [&](const Notice& notice) { send_notice(*external, *vob, notice); }});
}

Json shared_members(io::Database& db, const Config& config, const std::string& auth_header) {
	require_export_auth(db, config, auth_header, "vob-roster:read");
	const auto vob = load_config(db, config);
	if (!vob) throw disabled();
	const auto rows = db.query("SELECT u.id, u.display_name, u.discord_username FROM organization_members m JOIN users u ON u.id = m.user_id WHERE m.organization_id = $1",
	                           {vob->organization_id});
	Json members = Json::array();
	for (const auto& row : rows.rows) {
		members.push_back(Json{{"userId", *row[0]}, {"displayName", row[1].value_or("")}, {"affiliation", "V.O.B"}, {"discordUsername", cmd::nullable(row[2])}});
	}
	return Json{{"members", std::move(members)}};
}

// ── パスキーの登録 ──────────────────────────────────────────

SignupPlan precheck_signup(io::Database& db, const Config& config, External* external, const std::string& token) {
	const auto vob = load_config(db, config);
	if (!vob || external == nullptr) throw invalid_token();
	const auto rows = db.query("SELECT id, discord_user_id, discord_username, " + cmd::iso("guild_joined_at") + ", organization_id, requires_approval "
	                           "FROM vob_registration_tokens WHERE token_hash = $1 AND consumed_at IS NULL AND revoked_at IS NULL AND expires_at > clock_timestamp()",
	                           {hash_token(token)});
	if (rows.empty()) throw invalid_token();
	const auto& row = rows.rows[0];
	SignupPlan plan{*row[0], {*row[1], row[2], row[3] ? core::parse_iso8601(*row[3]) : std::nullopt, *row[4], row[5] == "t"}, *vob};
	// 発行の後でサーバーを抜けた人・別の経路で連携した人は通さない。
	bool member = false;
	try {
		member = fetch_member(external->fetch, *vob, plan.token.discord_user_id).has_value();
	} catch (const std::exception&) {
		core::log::error("[vob] membership could not be confirmed at sign-up");
	}
	if (!member || is_linked(db, plan.token.discord_user_id)) throw invalid_token();
	return plan;
}

bool apply_signup(io::Database& tx, const std::string& user_id, const SignupPlan& plan) {
	const auto& token = plan.token;
	if (tx.query("UPDATE vob_registration_tokens SET consumed_at = clock_timestamp(), consumed_by_user_id = $2 WHERE id = $1 AND consumed_at IS NULL "
	             "AND revoked_at IS NULL AND expires_at > clock_timestamp() RETURNING id", {plan.token_id, user_id}).empty()) {
		throw invalid_token();
	}
	try {
		tx.query("UPDATE users SET discord_id = $2, discord_username = $3, registration_origin = 'discord_vob', registration_place_id = $4 WHERE id = $1",
		         {user_id, token.discord_user_id, token.discord_username, token.organization_id});
	} catch (const io::DbError& error) {
		// 同時に同じ Discord ID が別のアカウントに連携された。
		if (error.sqlstate() == "23505") throw invalid_token();
		throw;
	}
	if (token.requires_approval) return true;
	tx.query("UPDATE users SET access_status = 'active', access_revision = 1, access_changed_at = now() WHERE id = $1", {user_id});
	tx.query("INSERT INTO organization_members (organization_id, user_id, role, joined_at) VALUES ($1, $2, 'member', now()) ON CONFLICT DO NOTHING",
	         {token.organization_id, user_id});
	tx.query("INSERT INTO access_decisions (id, target_user_id, expected_revision, before_status, after_status, reason_code) "
	         "VALUES ($1, $2, 0, 'pending', 'active', 'vob_discord_registration')", {random_uuid(), user_id});
	return false;
}

} // namespace cr::app::vob

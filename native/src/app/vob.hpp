// Domain: vob-registration
// @implements SPEC-VOB-DISCORD-REGISTRATION
#pragma once
// V.O.B の Discord からの登録 (server/src/vob/、spec/feature/vob-discord-registration.md)。
//
// Discord の slash command /register が、サーバーに参加している本人だけに見える 1 回限りの登録リンクを返す。
// そのリンクからパスキーで登録すると Discord が連携され、V.O.B の組織に入る (参加から日が浅い人は管理者の許可待ち)。
// 設定は管理画面で書く discord_bot_settings の 1 行だけ (環境変数からは読まない)。欠け・無効・復号できないトークンは機能ごと無効。

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "app/external.hpp"
#include "app/session_store.hpp"

namespace cr::app {
class Dispatcher;
}
namespace cr::app::chain {
class Service;
}

namespace cr::app::vob {

using MaybeText = std::optional<std::string>;
/** 時刻はミリ秒。 */
using MaybeTime = std::optional<std::int64_t>;

/** 保存値 (復号済み)。 */
struct Settings {
	bool enabled = false;
	MaybeText application_id, public_key_hex, bot_token, guild_id, organization_id, admin_channel_id;
	/** 無い・整数でないのは nullopt。 */
	std::optional<int> approval_window_days = 7;
	bool has_bot_token = false;
	bool bot_token_unreadable = false;
	MaybeText updated_at;
};

/** 揃っていて形の正しい、使える設定。 */
struct VobConfig {
	std::string application_id, public_key_hex, bot_token, guild_id, organization_id;
	MaybeText admin_channel_id;
	int approval_window_days = 7;
	std::string frontend_url;
};

/** Discord の ID の形 (数字 5〜25 桁)。 */
bool is_snowflake(std::string_view text);
std::optional<VobConfig> parse_config(const Settings& settings, const std::string& frontend_url);
Settings load_settings(io::Database& db, const Config& config);
std::optional<VobConfig> load_config(io::Database& db, const Config& config);

/** Discord の署名 (Ed25519、対象は timestamp + 本文)。前後 5 分を超えた timestamp は再送とみなして断る。 */
bool verify_signature(const std::string& public_key_hex, const std::string& signature_hex, const std::string& timestamp, const std::string& body,
                      std::int64_t now_seconds);
bool requires_approval(MaybeTime guild_joined_at, std::int64_t now, int window_days);

struct Member {
	std::string discord_user_id;
	MaybeText username;
	MaybeTime joined_at;
};
/** サーバーに参加していなければ nullopt。確かめられなければ例外 (参加済みとはみなさない)。 */
std::optional<Member> fetch_member(const Outbound& fetch, const VobConfig& config, const std::string& discord_user_id);

// ── 登録トークン (平文は Discord の応答だけに出し、DB には SHA-256 を置く) ──

struct TokenRequest {
	std::string discord_user_id;
	MaybeText discord_username;
	MaybeTime guild_joined_at;
	std::string organization_id;
	bool requires_approval = false;
};
struct IssuedToken {
	std::string token;
	std::int64_t expires_at = 0;
};
/** 同じ Discord ID の未使用のトークンは失効させる (最後の 1 本だけが有効)。 */
IssuedToken issue_token(io::Database& db, const TokenRequest& request, std::int64_t now);
/** 期限から 1 日を過ぎた未使用の行を消す (使った行は審査の表示のため残す)。 */
std::size_t sweep_tokens(io::Database& db);

// ── 管理者だけが見えるチャンネルへの知らせ ──

struct Notice {
	std::string result; // issued / issued_needs_approval / not_member / already_linked / pending_signup
	std::string discord_user_id;
	MaybeText discord_username;
	MaybeTime guild_joined_at;
	MaybeTime token_expires_at;
};
std::string sanitize_for_notice(const std::string& value);
std::string format_notice(const Notice& notice);
/** 待たずに送る。チャンネルが未設定なら送らない。失敗は記録だけ。 */
void send_notice(External& external, const VobConfig& config, const Notice& notice);

// ── slash command ──

struct InteractionDeps {
	const VobConfig& config;
	std::int64_t now = 0;
	std::function<bool(const std::string&)> is_linked;
	std::function<std::optional<Member>(const std::string&)> fetch_member;
	std::function<IssuedToken(const TokenRequest&)> issue;
	std::function<void(const Notice&)> notify;
};
/** 署名を確かめた本文への応答。 */
Json handle_interaction(const Json& body, const InteractionDeps& deps);

/** POST /api/discord/vob/interactions。失敗は例外 (AppError など)。 */
Json interactions(io::Database& db, const Config& config, External* external, const std::string& signature, const std::string& timestamp,
                  const std::string& body);
/** GET /api/vob/shared-members: GLab に見せるのは表示名・所属・Discord 名だけ。 */
Json shared_members(io::Database& db, const Config& config, const std::string& auth_header);

// ── パスキーの登録 (signup-finish) から使う口 ──

struct SignupPlan {
	std::string token_id;
	TokenRequest token;
	VobConfig config;
};
/** 登録の challenge を使う前の確認: 有効な設定と、まだ使え、ほかのアカウントに連携済みでない登録リンク。だめなら 422。 */
SignupPlan find_signup(io::Database& db, const Config& config, const External* external, const std::string& token);
/** 今もサーバーに居るか。Discord に確かめられなければ例外。 */
bool is_still_member(const External& external, const SignupPlan& plan);
/** 登録リンクが使えないときの 422。 */
AppError invalid_signup_link();
/** 利用者の行を作った直後に同じ transaction で呼ぶ。許可待ちなら true。 */
bool apply_signup(io::Database& tx, const std::string& user_id, const SignupPlan& plan);

/** /auth の module "discord_bot" (system admin だけ)。 */
void register_commands(Dispatcher& dispatcher, External& external);
/** POST /api/discord-bot/register-commands (system admin だけ)。 */
void register_chains(chain::Service& chains, External& external);

} // namespace cr::app::vob

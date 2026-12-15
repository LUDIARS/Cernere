#pragma once
// MFA (auth/mfa-records.ts・mfa-user.ts・mfa-totp.ts・mfa-mail.ts・mfa-challenge.ts・mfa-settings.ts・mfa-contract.ts・
// http/mfa-handler.ts)。
//
// 段階 2 の範囲: 券 (Redis)・TOTP・メールの OTP の照合・管理の開始 (パスワード)・要素の追加と削除・REST と guest の
// verify と send-code (composite は composite-ws と一緒に段階 3)。メールの送信そのもの (SES / SMTP) は段階 3 なので MailSender として外から渡す
// (無ければ、送り元を設定していても送れないので 501)。passkey の action proof による管理の開始・onsite の開始も段階 3 (501)。

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "app/config.hpp"
#include "io/pg.hpp"
#include "io/redis.hpp"
#include "lapilli/json.hpp"

namespace cr::app {

using Json = lapilli::json::Json;

std::string verification_code();
struct MailMessage {
	std::string to;
	std::string subject;
	std::string text;
};
/** メールを 1 通送る。失敗は例外。 */
using MailSender = std::function<void(const MailMessage&)>;

struct MfaDeps {
	io::Database& db;
	io::Redis& redis;
	const Config& config;
	/** 無ければメールを送れない。 */
	MailSender mail;
};

inline constexpr std::int64_t mfa_ttl_seconds = 300;

// ── TOTP (RFC 6238、Authenticator 互換) ───────────────────────
std::string new_totp_secret();
/** 一致した step (lastStep より後のものだけ)。合わなければ nullopt。秘密鍵の形が違えば例外。 */
std::optional<std::int64_t> verify_totp_step(const std::string& secret, const std::string& code, std::int64_t last_step,
                                             std::int64_t now_ms);
/** テスト用: その時刻の 6 桁。 */
std::string totp_code_at(const std::string& secret, std::int64_t step);
std::string totp_provisioning_uri(const std::string& secret, const std::string& account);

// ── 利用者の要素の状態 ─────────────────────────────────────────
struct MfaUser {
	std::string id;
	std::string login;
	std::optional<std::string> display_name;
	std::optional<std::string> email;
	std::string role;
	std::optional<std::string> password_hash;
	bool mfa_enabled = false;
	Json mfa_methods = Json::array();
	bool totp_enabled = false;
	std::optional<std::string> totp_secret;
	std::optional<std::int64_t> totp_last_step;
	std::int64_t mfa_revision = 0;
	std::int64_t auth_epoch = 0;
	std::optional<std::string> phone_number;
	bool phone_verified = false;
};
/** mfaSnapshot: 要素・パスワード・宛先が変われば変わる (sha256 hex)。 */
std::string mfa_snapshot(const MfaUser& user);
std::vector<std::string> enabled_mfa_methods(const MfaUser& user);
/** loadMfaUser: 居なければ 401 "User no longer exists"。 */
MfaUser load_mfa_user(io::Database& db, const std::string& user_id);

// ── 経路 ─────────────────────────────────────────────────────
using MfaComplete = std::function<Json(const MfaUser& user, io::Database& tx, const Json& authentication)>;

/** sendMfaChallengeCode。purpose は rest | guest | composite | manage。 */
void send_mfa_challenge_code(MfaDeps& d, const std::string& token, const std::string& method, const std::string& purpose,
                             const std::optional<std::string>& binding = std::nullopt,
                             const std::optional<std::string>& project_key = std::nullopt);
/** verifyMfaChallenge。 */
Json verify_mfa_challenge(MfaDeps& d, const std::string& token, const std::string& method, const std::string& code,
                          const std::string& purpose, const std::optional<std::string>& binding,
                          const std::optional<std::string>& project_key, const MfaComplete& complete);
/** issueMfaLogin: トークン対と refresh session。 */
Json issue_mfa_login(MfaDeps& d, const MfaUser& user, io::Database& tx, const Json& authentication);

/** parseMfaInput: 知らない鍵・型違い・長すぎる値は 400 "Invalid MFA request"。 */
Json parse_mfa_input(const Json& body);
/** requireMfaMethod。 */
std::string require_mfa_method(const Json& input);

/** handleMfaRoute (http/mfa-handler.ts)。 */
Json handle_mfa_route(MfaDeps& d, const std::string& action, const Json& body, const std::string& auth_header,
                      const std::string& action_proof);

/**
 * http/mfa-routes.ts の 1 本: 本文 (POST) の JSON を読み、送り元ごとに 60 回 / 60 秒で数え、handle_mfa_route を呼ぶ。
 * 業務エラーは classifyError と同じ status・文言 (code は付けない)、それ以外は 503 "MFA is temporarily unavailable"。
 */
struct MfaHttpReply {
	int status = 200;
	Json body;
};
MfaHttpReply run_mfa_route(MfaDeps& d, const std::string& action, bool post, const std::string& body, const std::string& auth_header,
                           const std::string& action_proof, const std::optional<std::string>& ip);

/** limitMfa ("mfa-limit:" + key を INCR して窓の中で数える)。超えたら 429。 */
void limit_mfa(io::Redis& redis, const std::string& key, std::int64_t maximum, std::int64_t seconds = 900);

/** テスト用: 券を作る (issueMfaTicket)。record は expiresAt を除いた中身。 */
std::string issue_mfa_ticket(io::Redis& redis, Json record);

} // namespace cr::app

#include "app/service.hpp"
#include "app/auth_code.hpp"
#include "app/federation.hpp"
#include "app/onsite.hpp"
#include "app/mfa.hpp"

#include <algorithm>
#include <iostream>
#include <array>
#include <regex>

#include <openssl/hmac.h>
#include <openssl/rand.h>

#include "app/auth_http.hpp"
#include "app/passkey.hpp"
#include "app/session_store.hpp"
#include "app/user_session.hpp"
#include "core/bcrypt.hpp"
#include "core/client_ip.hpp"
#include "core/jwt.hpp"
#include "core/secret_box.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"

namespace cr::app {

namespace {

constexpr std::string_view base32_alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
constexpr std::int64_t totp_period_seconds = 30;

bool all_digits(const std::string& s, std::size_t n) {
	return s.size() == n && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

std::string decode_totp_secret(const std::string& secret) {
	if (secret.size() != 32 || !std::all_of(secret.begin(), secret.end(), [](char c) {
		    return (c >= 'A' && c <= 'Z') || (c >= '2' && c <= '7');
	    })) {
		throw std::runtime_error("Invalid TOTP key encoding");
	}
	std::string bytes;
	std::uint32_t value = 0;
	int bits = 0;
	for (char c : secret) {
		value = (value << 5) | static_cast<std::uint32_t>(base32_alphabet.find(c));
		bits += 5;
		if (bits >= 8) {
			bits -= 8;
			bytes.push_back(static_cast<char>((value >> bits) & 0xff));
		}
	}
	return bytes;
}

std::string code_at(const std::string& key, std::int64_t step) {
	std::array<unsigned char, 8> counter{};
	auto v = static_cast<std::uint64_t>(step);
	for (int i = 7; i >= 0; --i) {
		counter[static_cast<std::size_t>(i)] = static_cast<unsigned char>(v & 0xff);
		v >>= 8;
	}
	unsigned char digest[EVP_MAX_MD_SIZE];
	unsigned int len = 0;
	if (!HMAC(EVP_sha1(), key.data(), static_cast<int>(key.size()), counter.data(), counter.size(), digest, &len) || len < 20) {
		throw std::runtime_error("HMAC-SHA1 failed");
	}
	const unsigned offset = digest[len - 1] & 15;
	const std::uint32_t bin = (static_cast<std::uint32_t>(digest[offset] & 0x7f) << 24) |
	                          (static_cast<std::uint32_t>(digest[offset + 1]) << 16) |
	                          (static_cast<std::uint32_t>(digest[offset + 2]) << 8) | digest[offset + 3];
	std::string code = std::to_string(bin % 1000000);
	return std::string(6 - code.size(), '0') + code;
}

// randomInt(0, 1_000_000) の 6 桁 (偏りの無いよう棄却する)。
std::string random_six_digits() {
	constexpr std::uint32_t range = 1000000;
	constexpr std::uint32_t limit = 0xffffffffu - (0xffffffffu % range);
	for (;;) {
		std::uint32_t r = 0;
		if (RAND_bytes(reinterpret_cast<unsigned char*>(&r), sizeof r) != 1) throw std::runtime_error("RAND_bytes failed");
		if (r >= limit) continue;
		std::string code = std::to_string(r % range);
		return std::string(6 - code.size(), '0') + code;
	}
}

// zod 4 の z.uuid() (RFC 9562 の版 1〜8 と variant、nil と max)。
bool is_zod_uuid(const std::string& s) {
	static const std::regex re(
	    "^([0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[1-8][0-9a-fA-F]{3}-[89abAB][0-9a-fA-F]{3}-[0-9a-fA-F]{12}|"
	    "00000000-0000-0000-0000-000000000000|ffffffff-ffff-ffff-ffff-ffffffffffff)$");
	return std::regex_match(s, re);
}

bool is_int(const Json& v) { return core::jwt::is_js_safe_integer(v); }

std::optional<std::string> opt_str(const io::PgValue& v) { return v ? std::optional<std::string>(*v) : std::nullopt; }

Json nullable_str(const std::optional<std::string>& v) { return v ? Json(*v) : Json(nullptr); }

bool truthy(const std::optional<std::string>& v) { return v && !v->empty(); }

// ── 券 (mfa-records.ts) ──────────────────────────────────────

struct MfaTicket {
	std::string key;
	std::string digest;
	std::string raw;
	Json record;
};

std::string ticket_key(const std::string& token) {
	static const std::regex re("^mfa_[A-Za-z0-9_-]{43}$");
	if (!std::regex_match(token, re)) throw AppError(401, "MFA challenge is invalid or expired");
	return "mfa-ticket:" + lapilli::crypto::sha256_hex(token);
}

bool valid_onsite(const Json& o) {
	if (o.is_null()) return true;
	if (!o.is_object()) return false;
	for (const auto& [k, v] : o.items()) {
		if (k == "minAssurance") {
			if (!(v == "high" || v == "medium")) return false;
		} else if (k == "allowedPlaceIds") {
			if (v.is_null()) continue;
			if (!v.is_array() || !std::all_of(v.begin(), v.end(), [](const Json& x) { return x.is_string(); })) return false;
		} else {
			return false;
		}
	}
	return o.contains("minAssurance") && o.contains("allowedPlaceIds");
}

// recordSchema (zod strict)。
bool valid_record(const Json& r) {
	if (!r.is_object()) return false;
	static const std::array<std::string_view, 6> purposes = {"rest", "guest", "composite", "manage", "settings", "project-token"};
	for (const auto& [k, v] : r.items()) {
		if (k == "userId") {
			if (!v.is_string() || !is_zod_uuid(v.get<std::string>())) return false;
		} else if (k == "purpose") {
			if (!v.is_string() || std::find(purposes.begin(), purposes.end(), v.get_ref<const std::string&>()) == purposes.end()) return false;
		} else if (k == "snapshot") {
			if (!v.is_string()) return false;
		} else if (k == "binding" || k == "projectKey") {
			if (!v.is_null() && !v.is_string()) return false;
		} else if (k == "mfaRevision") {
			if (!is_int(v) || v.get<std::int64_t>() < 0) return false;
		} else if (k == "onsite") {
			if (!valid_onsite(v)) return false;
		} else if (k == "expiresAt") {
			if (!is_int(v)) return false;
		} else {
			return false;
		}
	}
	for (const char* required : {"userId", "purpose", "snapshot", "binding", "projectKey", "expiresAt"}) {
		if (!r.contains(required)) return false;
	}
	return true;
}

std::optional<MfaTicket> load_ticket(io::Redis& redis, const std::string& key) {
	const auto raw = redis.get(key);
	if (!raw) return std::nullopt;
	const auto parsed = lapilli::json::try_parse(*raw);
	if (!parsed || !valid_record(*parsed)) throw AppError(401, "MFA challenge is invalid");
	if ((*parsed)["expiresAt"].get<std::int64_t>() <= core::now_ms()) return std::nullopt;
	return MfaTicket{key, key.substr(std::string_view("mfa-ticket:").size()), *raw, *parsed};
}

Json nullable_opt(const std::optional<std::string>& v) { return v ? Json(*v) : Json(nullptr); }

MfaTicket read_ticket(io::Redis& redis, const std::string& token, const std::string& purpose,
                      const std::optional<std::string>& binding, const std::optional<std::string>& project_key) {
	auto ticket = load_ticket(redis, ticket_key(token));
	if (!ticket) throw AppError(401, "MFA challenge is invalid or expired");
	const Json& r = ticket->record;
	if (r["purpose"] != purpose || r["binding"] != nullable_opt(binding) || r["projectKey"] != nullable_opt(project_key)) {
		throw AppError(401, "MFA challenge does not match this operation");
	}
	return *ticket;
}

std::int64_t remaining_seconds(const MfaTicket& t) {
	const std::int64_t s = (t.record["expiresAt"].get<std::int64_t>() - core::now_ms()) / 1000;
	if (s < 1) throw AppError(401, "MFA challenge expired");
	return s;
}

const char* const consume_script = R"(
if redis.call('GET', KEYS[1]) ~= ARGV[1] then return 0 end
if ARGV[2] ~= '' and redis.call('GET', KEYS[2]) ~= ARGV[2] then return 0 end
if ARGV[3] ~= '' and redis.call('GET', KEYS[4]) ~= ARGV[3] then return 0 end
redis.call('DEL', KEYS[1], KEYS[2], KEYS[3], KEYS[4])
return 1
)";

void consume_ticket(io::Redis& redis, const MfaTicket& t, const std::string& mail_raw = {}, const std::string& onsite_raw = {}) {
	(void)remaining_seconds(t);
	const auto r = redis.eval(consume_script,
	                          {t.key, "mfa-mail:" + t.digest, "mfa-setup:" + t.digest, "mfa-onsite:" + t.digest},
	                          {t.raw, mail_raw, onsite_raw});
	if (r.type != io::RedisReply::Type::integer || r.integer != 1) {
		throw AppError(401, "MFA challenge expired, changed, or was already used");
	}
}

void count_attempt(io::Redis& redis, const MfaTicket& t) {
	limit_mfa(redis, "verify-user:" + t.record["userId"].get<std::string>(), 20);
	limit_mfa(redis, "verify-ticket:" + t.digest, 5, mfa_ttl_seconds);
}

// ── 利用者 (mfa-user.ts) ─────────────────────────────────────

MfaUser read_user(io::Database& db, const std::string& user_id, bool for_update) {
	if (!is_uuid(user_id)) throw AppError(401, "User no longer exists");
	const auto rows = db.query(
	    std::string("SELECT id::text AS id, login, display_name, email, role, password_hash, mfa_enabled, mfa_methods::text AS mfa_methods, "
	                "totp_enabled, totp_secret, totp_last_step, mfa_revision, auth_epoch, phone_number, phone_verified "
	                "FROM users WHERE id = $1::uuid") +
	        (for_update ? " FOR UPDATE" : " LIMIT 1"),
	    {user_id});
	if (rows.empty()) throw AppError(401, "User no longer exists");
	MfaUser u;
	u.id = *rows.at(0, "id");
	u.login = rows.at(0, "login").value_or("");
	u.display_name = opt_str(rows.at(0, "display_name"));
	u.email = opt_str(rows.at(0, "email"));
	u.role = rows.at(0, "role").value_or("general");
	u.password_hash = opt_str(rows.at(0, "password_hash"));
	u.mfa_enabled = rows.at(0, "mfa_enabled") == std::optional<std::string>("t");
	u.mfa_methods = rows.at(0, "mfa_methods") ? lapilli::json::parse(*rows.at(0, "mfa_methods")) : Json(nullptr);
	u.totp_enabled = rows.at(0, "totp_enabled") == std::optional<std::string>("t");
	u.totp_secret = opt_str(rows.at(0, "totp_secret"));
	if (const auto v = rows.at(0, "totp_last_step")) u.totp_last_step = std::stoll(*v);
	u.mfa_revision = std::stoll(rows.at(0, "mfa_revision").value_or("0"));
	u.auth_epoch = std::stoll(rows.at(0, "auth_epoch").value_or("0"));
	u.phone_number = opt_str(rows.at(0, "phone_number"));
	u.phone_verified = rows.at(0, "phone_verified") == std::optional<std::string>("t");
	return u;
}

void assert_snapshot(const MfaUser& user, const std::string& expected) {
	if (mfa_snapshot(user) != expected) throw AppError(409, "Authentication settings changed. Start again.");
}

bool contains(const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }

bool is_method_allowed(const MfaUser& user, const MfaTicket& t, const std::string& method) {
	const auto onsite = t.record.find("onsite");
	if (onsite != t.record.end() && !onsite->is_null()) return method == "onsite";
	return method != "onsite" && user.mfa_enabled && contains(enabled_mfa_methods(user), method);
}

// completedAuthentication。
Json completed_authentication(const std::string& method, std::int64_t revision) {
	const std::int64_t now = core::now_ms();
	Json amr = method == "password" ? Json::array({"pwd"})
	           : method == "passkey" ? Json::array({"pop", "mfa"})
	           : method == "onsite"  ? Json::array({"pwd", "mfa"})
	                                 : Json::array({"pwd", "otp", "mfa"});
	Json a = Json::object();
	a["authTime"] = now / 1000;
	a["authTimeMs"] = now;
	a["revision"] = revision;
	a["amr"] = std::move(amr);
	return a;
}

// ── メール (mfa-mail.ts) ─────────────────────────────────────

std::string mail_code_hash(const Config& config, const MfaTicket& t, const std::string& code) {
	return lapilli::crypto::hmac_sha256_hex(config.jwt_secret, "mfa-email:" + t.digest + ":" + code);
}

void send_mfa_mail(MfaDeps& d, const MfaTicket& t, const std::optional<std::string>& email) {
	if (!truthy(email) || !d.config.mfa_mail_configured) throw AppError(503, "MFA email delivery is not configured");
	if (!d.mail) throw AppError(501, "MFA email delivery is not available in this server build");
	const std::string uid = t.record["userId"].get<std::string>();
	limit_mfa(d.redis, "send-spacing:" + uid, 1, 60);
	limit_mfa(d.redis, "send-ticket:" + t.digest, 3, 300);
	limit_mfa(d.redis, "send-user:" + uid, 5);
	const std::string code = random_six_digits();
	const std::string raw = mail_code_hash(d.config, t, code);
	const std::string key = "mfa-mail:" + t.digest;
	d.redis.set_ex(key, raw, remaining_seconds(t));
	try {
		d.mail(MailMessage{*email, "【Cernere】本人確認コード",
		                   "Cernere の本人確認コードは " + code +
		                       " です。\n有効期限は認証開始から5分、入力は5回までです。\n心当たりがない場合は入力・共有しないでください。"});
	} catch (...) {
		// この送信の code だけを消す (並行する操作の分は消さない)。
		d.redis.eval("if redis.call('GET', KEYS[1]) == ARGV[1] then return redis.call('DEL', KEYS[1]) end return 0", {key}, {raw});
		throw AppError(503, "MFA email could not be sent. Please retry later.");
	}
}

std::string verify_mfa_mail(MfaDeps& d, const MfaTicket& t, const std::string& code) {
	const auto expected = d.redis.get("mfa-mail:" + t.digest);
	const std::string actual = mail_code_hash(d.config, t, code);
	if (!all_digits(code, 6) || !expected || expected->size() != actual.size() ||
	    !lapilli::crypto::constant_time_equal(*expected, actual)) {
		throw AppError(401, "Invalid or expired MFA code");
	}
	return *expected;
}

std::string decrypt_totp(const Config& config, const std::string& stored) {
	if (!config.secret_key) throw std::runtime_error("CERNERE_SECRET_KEY is not set");
	return core::secret_box::decrypt(*config.secret_key, stored);
}

// ── 管理 (mfa-settings.ts) ───────────────────────────────────

struct MfaActor {
	std::string user_id;
	std::string token;
	std::string action_proof;
};

Json begin_mfa_challenge(MfaDeps& d, const MfaUser& user, const std::string& purpose, const std::optional<std::string>& binding,
                         const std::optional<std::string>& project_key) {
	const auto methods = enabled_mfa_methods(user);
	if (!user.mfa_enabled) throw AppError(409, "MFA is not enabled");
	if (methods.empty()) {
		throw AppError(503, "No supported MFA factor is configured. Use a registered passkey or another login method.");
	}
	limit_mfa(d.redis, "issue:" + user.id, 10);
	Json record = Json::object();
	record["userId"] = user.id;
	record["snapshot"] = mfa_snapshot(user);
	record["purpose"] = purpose;
	record["binding"] = nullable_opt(binding);
	record["projectKey"] = nullable_opt(project_key);
	record["mfaRevision"] = user.mfa_revision;
	record["onsite"] = nullptr;
	Json out = Json::object();
	out["mfaRequired"] = true;
	out["mfaToken"] = issue_mfa_ticket(d.redis, std::move(record));
	out["mfaMethods"] = Json::array();
	for (const auto& m : methods) out["mfaMethods"].push_back(m);
	return out;
}

Json issue_management(MfaDeps& d, const MfaUser& user, const MfaActor& actor) {
	Json record = Json::object();
	record["userId"] = user.id;
	record["purpose"] = "settings";
	record["snapshot"] = mfa_snapshot(user);
	record["binding"] = http_action_binding(actor.token);
	record["projectKey"] = nullptr;
	return Json{{"managementToken", issue_mfa_ticket(d.redis, std::move(record))}};
}

Json mfa_status(MfaDeps& d, const std::string& user_id) {
	const MfaUser user = read_user(d.db, user_id, false);
	const bool has_passkey = !d.db.query("SELECT 1 FROM passkeys WHERE user_id = $1::uuid LIMIT 1", {user_id}).empty();
	Json out = Json::object();
	out["mfaEnabled"] = user.mfa_enabled;
	out["methods"] = Json::array();
	for (const auto& m : enabled_mfa_methods(user)) out["methods"].push_back(m);
	out["totpEnabled"] = user.totp_enabled;
	out["emailEnabled"] = user.mfa_methods.is_array() && std::find(user.mfa_methods.begin(), user.mfa_methods.end(), Json("email")) != user.mfa_methods.end();
	out["hasPassword"] = truthy(user.password_hash);
	out["hasPasskey"] = has_passkey;
	out["hasEmail"] = truthy(user.email);
	out["totpAvailable"] = d.config.secret_key.has_value();
	out["emailMfaAvailable"] = d.config.mfa_mail_configured && static_cast<bool>(d.mail);
	out["hasPhone"] = truthy(user.phone_number);
	out["phoneVerified"] = user.phone_verified;
	out["smsAvailable"] = false;
	return out;
}

Json begin_mfa_management(MfaDeps& d, const MfaActor& actor, const std::optional<std::string>& password) {
	const MfaUser user = read_user(d.db, actor.user_id, false);
	if (!actor.action_proof.empty()) {
		consume_action_proof(d.redis, actor.action_proof, {user.id, http_action_binding(actor.token), "mfa.manage", user.id});
		return issue_management(d, user, actor);
	}
	// パスワードの試行だけを数える (成功も数えると、普通の変更を何度かしただけで自分の設定から締め出される)。
	limit_mfa(d.redis, "manage:" + actor.user_id, 10);
	if (!truthy(user.password_hash) || !truthy(password) || !core::bcrypt::compare(*password, *user.password_hash)) {
		throw AppError(403, "Re-enter your password or verify a registered passkey");
	}
	if (user.mfa_enabled) return begin_mfa_challenge(d, user, "manage", http_action_binding(actor.token), std::nullopt);
	return issue_management(d, user, actor);
}

MfaTicket settings_ticket(MfaDeps& d, const MfaActor& actor, const std::string& token) {
	MfaTicket t = read_ticket(d.redis, token, "settings", http_action_binding(actor.token), std::nullopt);
	if (t.record["userId"] != actor.user_id) throw AppError(403, "MFA user mismatch");
	return t;
}

Json setup_totp(MfaDeps& d, const MfaActor& actor, const std::string& token) {
	const MfaTicket t = settings_ticket(d, actor, token);
	const MfaUser user = read_user(d.db, actor.user_id, false);
	assert_snapshot(user, t.record["snapshot"].get<std::string>());
	if (user.totp_enabled) throw AppError(409, "Authenticator is already registered. Disable it before replacement.");
	if (!d.config.secret_key) throw std::runtime_error("CERNERE_SECRET_KEY is not set");
	const std::string key = "mfa-setup:" + t.digest;
	d.redis.set_ex_nx(key, core::secret_box::encrypt(*d.config.secret_key, new_totp_secret()), remaining_seconds(t));
	const auto stored = d.redis.get(key);
	if (!stored) throw AppError(401, "MFA setup expired");
	const std::string secret = decrypt_totp(d.config, *stored);
	Json out = Json::object();
	out["secret"] = secret;
	out["provisioningUri"] = totp_provisioning_uri(secret, user.email ? *user.email : user.login);
	return out;
}

void setup_email_mfa(MfaDeps& d, const MfaActor& actor, const std::string& token) {
	const MfaTicket t = settings_ticket(d, actor, token);
	const MfaUser user = read_user(d.db, actor.user_id, false);
	assert_snapshot(user, t.record["snapshot"].get<std::string>());
	if (contains(enabled_mfa_methods(user), "email")) throw AppError(409, "Email MFA is already enabled");
	send_mfa_mail(d, t, user.email);
}

void change_mfa_factor(MfaDeps& d, const MfaActor& actor, const std::string& token, const std::string& method, bool enable,
                       const std::string& code) {
	const MfaTicket t = settings_ticket(d, actor, token);
	count_attempt(d.redis, t);
	d.db.transaction([&](io::Database& tx) {
		const MfaUser user = read_user(tx, actor.user_id, true);
		assert_snapshot(user, t.record["snapshot"].get<std::string>());
		if (contains(enabled_mfa_methods(user), method) == enable) throw AppError(409, "MFA factor already has the requested state");
		std::optional<std::string> totp_secret = user.totp_secret;
		io::PgValue totp_last_step;
		if (user.totp_last_step) totp_last_step = std::to_string(*user.totp_last_step);
		std::string mail_raw;
		if (enable && method == "totp") {
			totp_secret = d.redis.get("mfa-setup:" + t.digest);
			if (!totp_secret) throw AppError(401, "Start Authenticator setup first");
			const auto step = verify_totp_step(decrypt_totp(d.config, *totp_secret), code, -1, core::now_ms());
			if (!step) throw AppError(401, "Invalid Authenticator code");
			totp_last_step = std::to_string(*step);
		}
		if (enable && method == "email") mail_raw = verify_mfa_mail(d, t, code);
		if (!enable && method == "totp") {
			totp_secret.reset();
			totp_last_step.reset();
		}
		consume_ticket(d.redis, t, mail_raw);
		// 移していない古い方式は残す (この操作で黙って無効にしない)。
		Json next = Json::array();
		if (user.mfa_methods.is_array()) {
			for (const auto& m : user.mfa_methods) {
				if (!m.is_string()) continue;
				if (!enable && m == method) continue;
				if (std::find(next.begin(), next.end(), m) == next.end()) next.push_back(m);
			}
		}
		if (enable && std::find(next.begin(), next.end(), Json(method)) == next.end()) next.push_back(method);
		const bool totp_enabled = method == "totp" ? enable : user.totp_enabled;
		tx.query(
		    "UPDATE users SET totp_secret = $2, totp_last_step = $3, totp_enabled = $4, mfa_methods = $5::jsonb, mfa_enabled = $6, "
		    "mfa_revision = $7, updated_at = now() WHERE id = $1::uuid",
		    {user.id, totp_secret ? io::PgValue(*totp_secret) : io::PgValue(),
		     totp_last_step, totp_enabled ? "true" : "false",
		     lapilli::json::stringify(next), next.empty() ? "false" : "true", std::to_string(user.mfa_revision + 1)});
		tx.query("DELETE FROM refresh_sessions WHERE user_id = $1::uuid", {user.id});
	});
	log_auth_event("user.mfa.settings.changed", Json{{"userId", actor.user_id}, {"provider", method}, {"enabled", enable}});
}

MfaActor require_actor(MfaDeps& d, const std::string& header, const std::string& action_proof) {
	const auto token = core::jwt::extract_bearer(header);
	if (!token) throw AppError(401, "User authentication required");
	const Json claims = verify_user_token(d.db, d.config, *token, core::now_ms() / 1000);
	return MfaActor{claims["sub"].get<std::string>(), *token, action_proof};
}

std::string str_or_empty(const Json& p, const char* key) {
	const auto it = p.find(key);
	return it != p.end() && it->is_string() ? it->get<std::string>() : std::string();
}

} // namespace

// ── 公開 ─────────────────────────────────────────────────────

std::string new_totp_secret() {
	const std::string bytes = lapilli::crypto::random_bytes(20);
	std::string encoded;
	std::uint32_t value = 0;
	int bits = 0;
	for (unsigned char b : bytes) {
		value = (value << 8) | b;
		bits += 8;
		while (bits >= 5) {
			bits -= 5;
			encoded.push_back(base32_alphabet[(value >> bits) & 31]);
		}
	}
	return encoded;
}

std::string totp_code_at(const std::string& secret, std::int64_t step) { return code_at(decode_totp_secret(secret), step); }

std::optional<std::int64_t> verify_totp_step(const std::string& secret, const std::string& code, std::int64_t last_step,
                                             std::int64_t now_ms) {
	if (!all_digits(code, 6) || now_ms < 0) return std::nullopt;
	std::string key = decode_totp_secret(secret);
	const std::int64_t current = now_ms / 1000 / totp_period_seconds;
	std::optional<std::int64_t> matched;
	for (std::int64_t step : {current - 1, current, current + 1}) {
		if (step < 0) continue;
		if (lapilli::crypto::constant_time_equal(code_at(key, step), code) && step > last_step) matched = step;
	}
	lapilli::crypto::cleanse(key);
	return matched;
}

std::string totp_provisioning_uri(const std::string& secret, const std::string& account) {
	std::string label = account;
	std::replace(label.begin(), label.end(), ':', ' ');
	return "otpauth://totp/" + lapilli::url::encode_uri_component("Cernere:" + label) + "?secret=" + secret +
	       "&issuer=Cernere&algorithm=SHA1&digits=6&period=30";
}

namespace {
bool allowed_place(const Json &requirement, const std::string &place) {
	const auto &allowed = requirement.at("allowedPlaceIds");
	return allowed.is_null() || std::find(allowed.begin(), allowed.end(), place) != allowed.end();
}
bool assurance_ok(const Json &p, const Json &requirement) {
	if (!p.contains("method") || !p.contains("assurance"))
		return false;
	auto &method = p.at("method"), &level = p.at("assurance");
	if (method != "passkey" && method != "face" && method != "face_passive")
		return false;
	return (level == "medium" && requirement.at("minAssurance") == "medium") || (level == "high" && method == "face");
}
Json start_onsite(MfaDeps &d, const std::string &token) {
	auto ticket = load_ticket(d.redis, ticket_key(token));
	if (!ticket)
		throw AppError(401, "MFA challenge is invalid or expired");
	const auto &r = ticket->record;
	if (!r.contains("onsite") || r.at("onsite").is_null())
		throw AppError(400, "This MFA challenge does not use onsite verification");
	if (!r.contains("mfaRevision"))
		throw AppError(409, "mfa_revision_changed");
	limit_mfa(d.redis, "onsite-start:" + ticket->digest, 10, mfa_ttl_seconds);
	auto rows = d.db.query("SELECT lan_id,place_id,lan_url,label FROM onsite_kiosks WHERE status='active' AND "
	                       "revoked_at IS NULL ORDER BY place_id,lan_id");
	Json kiosks = Json::array();
	for (auto &k : rows.rows)
		if (allowed_place(r.at("onsite"), *k[1]))
			kiosks.push_back(
			    Json{{"lanId", *k[0]}, {"placeId", *k[1]}, {"lanUrl", *k[2]}, {"label", nullable_str(k[3])}});
	if (kiosks.empty())
		throw AppError(503, "No onsite kiosk is available for this service");
	auto nonce = lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32));
	auto result = d.redis.eval(R"(
if redis.call('GET',KEYS[3])~=ARGV[3] then return 0 end
local previous=redis.call('GET',KEYS[2])
if previous and string.match(previous,'^mfa%-onsite%-nonce:%x+$') and redis.call('GET',previous)==ARGV[1] then redis.call('DEL',previous) end
redis.call('DEL',KEYS[4])
redis.call('SET',KEYS[1],ARGV[1],'EX',ARGV[2])
redis.call('SET',KEYS[2],KEYS[1],'EX',ARGV[2])
return 1
)",
	                           {"mfa-onsite-nonce:" + lapilli::crypto::sha256_hex(nonce),
	                            "mfa-onsite-current:" + ticket->digest, ticket->key, "mfa-onsite:" + ticket->digest},
	                           {ticket->digest, std::to_string(remaining_seconds(*ticket)), ticket->raw});
	if (result.integer != 1)
		throw AppError(401, "MFA challenge is invalid or expired");
	return Json{
	    {"nonce", nonce}, {"expiresAt", core::to_iso8601(r.at("expiresAt").get<std::int64_t>())}, {"kiosks", kiosks}};
}
} // namespace
void commit_onsite(io::Database &tx, io::Redis &redis, const Json &p, const std::string &place) {
	auto key = "mfa-onsite-nonce:" + lapilli::crypto::sha256_hex(p.at("nonce").get<std::string>());
	auto digest = redis.get(key).value_or("");
	if (digest == "used")
		throw AppError(409, "nonce_used");
	if (digest.size() != 64 || digest.find_first_not_of("0123456789abcdef") != digest.npos)
		throw AppError(404, "nonce_unknown");
	auto ticket = load_ticket(redis, "mfa-ticket:" + digest);
	if (!ticket || !ticket->record.contains("onsite") || ticket->record.at("onsite").is_null())
		throw AppError(404, "nonce_unknown");
	auto &r = ticket->record;
	if (p.at("sub") != r.at("userId"))
		throw AppError(403, "subject_mismatch");
	auto now = core::now_ms();
	if (std::abs(now - p.at("issuedAt").get<std::int64_t>()) > 120000)
		throw AppError(400, "stale");
	if (!assurance_ok(p, r.at("onsite")))
		throw AppError(403, "assurance_insufficient");
	if (p.at("placeId") != place || !allowed_place(r.at("onsite"), place))
		throw AppError(403, "place_not_allowed");
	auto uid = r.at("userId").get<std::string>();
	auto rows = tx.query("SELECT mfa_revision FROM users WHERE id=$1 FOR SHARE", {uid});
	if (rows.empty() || !r.contains("mfaRevision") || r.at("mfaRevision") != std::stoll(*rows.rows.front()[0]))
		throw AppError(409, "mfa_revision_changed");
	Json evidence = {{"userId", uid},    {"method", p.at("method")}, {"assurance", p.at("assurance")},
	                 {"placeId", place}, {"lanId", p.at("lanId")},   {"issuedAt", p.at("issuedAt")},
	                 {"acceptedAt", now}};
	auto result = redis.eval(
	    R"(
local bound=redis.call('GET',KEYS[1])
if bound=='used' then return -1 end
if bound~=ARGV[1] or redis.call('GET',KEYS[2])~=ARGV[2] or redis.call('GET',KEYS[4])~=KEYS[1] then return 0 end
redis.call('SET',KEYS[1],'used','KEEPTTL')
redis.call('SET',KEYS[3],ARGV[3],'EX',ARGV[4])
return 1
)",
	    {key, ticket->key, "mfa-onsite:" + digest, "mfa-onsite-current:" + digest},
	    {digest, ticket->raw, lapilli::json::stringify(evidence), std::to_string(remaining_seconds(*ticket))});
	if (result.integer == -1)
		throw AppError(409, "nonce_used");
	if (result.integer != 1)
		throw AppError(404, "nonce_unknown");
}
// Composite onsite is a step-up of a live bearer, scoped to the complete browser intent.
std::optional<Json> service::onsite_step(AuthDeps &d, bool begin, const std::string &token, const std::string &binding,
                                         const std::string &user, const Json &requirement, const std::string &bearer) {
	auto &redis = d.sessions.redis();
	MfaDeps deps{d.db, redis, d.config, d.mail};
	if (begin) {
		auto u = load_mfa_user(d.db, user);
		limit_mfa(redis, "issue:" + user, 10);
		Json record{{"userId", user}, {"snapshot", mfa_snapshot(u)}, {"purpose", "composite"},
		            {"binding", binding}, {"projectKey", "glab"}, {"mfaRevision", u.mfa_revision}, {"onsite", requirement}};
		auto ticket = issue_mfa_ticket(redis, record);
		auto out = start_onsite(deps, ticket);
		out["mfaToken"] = ticket;
		return out;
	}
	if (token.empty()) throw AppError(400, "Onsite ticket required");
	auto t = read_ticket(redis, token, "composite", binding, "glab");
	if (t.record.at("userId") != user || !t.record.contains("onsite") || t.record.at("onsite") != requirement)
		throw AppError(403, "Onsite login no longer matches the current service policy");
	try {
		verify_mfa_challenge(deps, token, "onsite", "", "composite", binding, "glab",
		    [&](const MfaUser &u, io::Database &tx, const Json &) -> Json {
			    if (u.id != user) throw AppError(403, "Onsite login subject mismatch");
			    verify_user_token(tx, d.config, bearer, core::now_ms()/1000);
			    require_service_access(tx, user);
			    return nullptr;
		    });
	} catch (const AppError &e) {
		if (e.code() == "onsite_pending") return Json{{"pending", true}};
		throw;
	}
	return std::nullopt;
}
std::optional<Json> project_onsite(AuthDeps &d, const Json &def, const std::string &project,
                                   const std::string &audience, const std::string &user, const std::string &bearer,
                                   const std::string &token) {
	auto requirement = onsite_requirement(def);
	if (!requirement) {
		if (!token.empty())
			throw AppError(403, "Onsite challenge does not match the current project requirement");
		return std::nullopt;
	}
	if (!def.contains("hub_url") || !is_composite_origin(def.at("hub_url"), project, d.config.is_development) ||
	    def.at("hub_url") != audience)
		throw AppError(403, "Invalid Composite destination");
	auto binding = http_action_binding(bearer);
	auto &redis = d.sessions.redis();
	if (token.empty()) {
		auto u = load_mfa_user(d.db, user);
		limit_mfa(redis, "issue:" + user, 10);
		Json r = {{"userId", user},        {"snapshot", mfa_snapshot(u)}, {"purpose", "project-token"},
		          {"binding", binding},    {"projectKey", project},       {"mfaRevision", u.mfa_revision},
		          {"onsite", *requirement}};
		return Json{{"error", "onsite_mfa_required"},
		            {"mfaRequired", true},
		            {"mfaToken", issue_mfa_ticket(redis, r)},
		            {"mfaMethods", Json::array({"onsite"})}};
	}
	auto ticket = read_ticket(redis, token, "project-token", binding, project);
	auto &record = ticket.record;
	if (record.at("userId") != user || !record.contains("onsite") || record.at("onsite").is_null() ||
	    record.at("onsite").at("minAssurance") != requirement->at("minAssurance") ||
	    record.at("onsite").at("allowedPlaceIds") != requirement->at("allowedPlaceIds"))
		throw AppError(403, "Onsite challenge does not match the current project requirement");
	MfaDeps deps{d.db, redis, d.config, d.mail};
	verify_mfa_challenge(
	    deps, token, "onsite", "", "project-token", binding, project,
	    [&](const MfaUser &u, io::Database &tx, const Json &) -> Json {
		    if (u.id != user)
			    throw AppError(403, "Onsite verification does not match this user");
		    auto rows = tx.query(
		        "SELECT key FROM managed_projects WHERE key=$1 AND is_active AND schema_definition=$2::jsonb FOR SHARE",
		        {project, def.dump()});
		    if (rows.empty())
			    throw AppError(403, "Onsite challenge does not match the current project requirement");
		    verify_user_token(tx, d.config, bearer, core::now_ms() / 1000);
		    require_service_access(tx, user);
		    return nullptr;
	    });
	return std::nullopt;
}
std::string mfa_snapshot(const MfaUser& u) {
	Json a = Json::array();
	a.push_back(nullable_str(u.password_hash));
	a.push_back(nullable_str(u.email));
	a.push_back(u.mfa_enabled);
	a.push_back(u.mfa_methods);
	a.push_back(u.totp_enabled);
	a.push_back(nullable_str(u.totp_secret));
	a.push_back(u.mfa_revision);
	return lapilli::crypto::sha256_hex(lapilli::json::stringify(a));
}

MfaUser load_mfa_user(io::Database& db, const std::string& user_id) { return read_user(db, user_id, false); }

std::vector<std::string> enabled_mfa_methods(const MfaUser& u) {
	const auto has = [&](const char* m) {
		return u.mfa_methods.is_array() && std::find(u.mfa_methods.begin(), u.mfa_methods.end(), Json(m)) != u.mfa_methods.end();
	};
	std::vector<std::string> out;
	if (u.totp_enabled && truthy(u.totp_secret) && has("totp")) out.emplace_back("totp");
	if (truthy(u.email) && has("email")) out.emplace_back("email");
	return out;
}

void limit_mfa(io::Redis& redis, const std::string& key, std::int64_t maximum, std::int64_t seconds) {
	static const char* const script = R"(
local count = redis.call('INCR', KEYS[1])
if count == 1 then redis.call('EXPIRE', KEYS[1], ARGV[1]) end
return count
)";
	const auto r = redis.eval(script, {"mfa-limit:" + key}, {std::to_string(seconds)});
	if (r.type != io::RedisReply::Type::integer || r.integer < 1) throw AppError(503, "MFA rate limiter is unavailable");
	if (r.integer > maximum) throw AppError(429, "MFA attempt limit reached. Please wait before retrying.");
}

std::string issue_mfa_ticket(io::Redis& redis, Json record) {
	const std::string token = "mfa_" + lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32));
	record["expiresAt"] = core::now_ms() + mfa_ttl_seconds * 1000;
	redis.set_ex(ticket_key(token), lapilli::json::stringify(record), mfa_ttl_seconds);
	return token;
}

void send_mfa_challenge_code(MfaDeps& d, const std::string& token, const std::string& method, const std::string& purpose,
                             const std::optional<std::string>& binding, const std::optional<std::string>& project_key) {
	const MfaTicket t = read_ticket(d.redis, token, purpose, binding, project_key);
	const MfaUser user = read_user(d.db, t.record["userId"].get<std::string>(), false);
	assert_snapshot(user, t.record["snapshot"].get<std::string>());
	if (method != "email" || !is_method_allowed(user, t, method)) throw AppError(400, "An enabled email MFA factor is required");
	send_mfa_mail(d, t, user.email);
}

Json verify_mfa_challenge(MfaDeps& d, const std::string& token, const std::string& method, const std::string& code,
                          const std::string& purpose, const std::optional<std::string>& binding,
                          const std::optional<std::string>& project_key, const MfaComplete& complete) {
	const MfaTicket t = read_ticket(d.redis, token, purpose, binding, project_key);
	const auto onsite_req = t.record.find("onsite");
	const bool onsite_ticket = onsite_req != t.record.end() && !onsite_req->is_null();
	// onsite は端末が約 2 秒ごとに問い合わせるので、code の推測の枠 (5 回) ではなく別の上限で数える。
	std::optional<std::string> onsite_raw;
	if (method == "onsite" && onsite_ticket) {
		limit_mfa(d.redis, "onsite-poll:" + t.digest, 300, mfa_ttl_seconds);
		onsite_raw = d.redis.get("mfa-onsite:" + t.digest);
		if (!onsite_raw) throw AppError(409, "onsite_pending", "onsite_pending");
	}
	if (!onsite_raw) count_attempt(d.redis, t);
	const std::string user_id = t.record["userId"].get<std::string>();
	Json result;
	d.db.transaction([&](io::Database& tx) {
		const MfaUser user = read_user(tx, user_id, true);
		assert_snapshot(user, t.record["snapshot"].get<std::string>());
		if (!is_method_allowed(user, t, method)) throw AppError(401, "MFA method is not enabled");
		std::optional<std::int64_t> step;
		std::string mail_raw;
		if (method == "onsite") {
			if (!onsite_raw) throw AppError(401, "MFA method is not enabled");
			const auto evidence = lapilli::json::try_parse(*onsite_raw);
			if (!evidence) throw AppError(401, "Onsite verification is invalid");
			const Json uid = evidence->is_object() && evidence->contains("userId") ? (*evidence)["userId"] : Json(nullptr);
			if (uid != user.id) throw AppError(401, "Onsite verification does not match this user");
			auto invalid = AppError(401, "Onsite verification is invalid");
			if (!t.record.contains("mfaRevision") || t.record.at("mfaRevision") != user.mfa_revision ||
			    !assurance_ok(*evidence, *onsite_req) || !evidence->contains("placeId") || !evidence->at("placeId").is_string() ||
			    !evidence->contains("lanId") || !evidence->at("lanId").is_string() || evidence->size()!=7 ||
			    !evidence->contains("issuedAt") || !is_int(evidence->at("issuedAt")) || !evidence->contains("acceptedAt") ||
			    !is_int(evidence->at("acceptedAt"))) throw invalid;
			auto accepted = evidence->at("acceptedAt").get<std::int64_t>();
			auto expires = t.record.at("expiresAt").get<std::int64_t>();
			auto place = evidence->at("placeId").get<std::string>();
			if (accepted > core::now_ms() || accepted < expires - mfa_ttl_seconds*1000 ||
			    std::abs(accepted - evidence->at("issuedAt").get<std::int64_t>())>120000 ||
			    !allowed_place(*onsite_req, place) ||
			    tx.query("SELECT lan_id FROM onsite_kiosks WHERE lan_id=$1 AND place_id=$2 AND status='active' "
			             "AND revoked_at IS NULL AND updated_at<=to_timestamp($3::double precision/1000) + interval '1 ms' FOR SHARE",
			             {evidence->at("lanId").get<std::string>(),place,std::to_string(accepted)}).empty()) throw invalid;
		} else if (method == "totp") {
			if (!truthy(user.totp_secret)) throw AppError(401, "TOTP is not configured");
			step = verify_totp_step(decrypt_totp(d.config, *user.totp_secret), code, user.totp_last_step.value_or(-1), core::now_ms());
			if (!step) throw AppError(401, "Invalid or already used Authenticator code. Wait for the next code.");
		} else {
			mail_raw = verify_mfa_mail(d, t, code);
		}
		const Json authentication = completed_authentication(method, user.mfa_revision);
		// 券は 1 回だけ (並行する要求のどれか 1 つ)。セッションを出す前に使い切る。
		consume_ticket(d.redis, t, mail_raw, onsite_raw.value_or(""));
		if (step) tx.query("UPDATE users SET totp_last_step = $2 WHERE id = $1::uuid", {user.id, std::to_string(*step)});
		result = complete(user, tx, authentication);
	});
	log_auth_event("user.mfa.verified", Json{{"userId", user_id}, {"provider", method}, {"purpose", purpose}});
	return result;
}

Json issue_mfa_login(MfaDeps& d, const MfaUser& user, io::Database& tx, const Json& authentication) {
	const TokenPair tokens = generate_token_pair(tx, d.config, user.id, user.role, authentication, user.auth_epoch, std::nullopt);
	tx.query("UPDATE users SET last_login_at = now(), updated_at = now() WHERE id = $1::uuid", {user.id});
	const std::string expires_at = core::to_iso8601(core::now_ms() + std::int64_t{30} * 24 * 60 * 60 * 1000);
	tx.query(
	    "INSERT INTO refresh_sessions (auth_epoch, id, user_id, refresh_token, authentication, expires_at) "
	    "VALUES ($1, $2, $3, $4, $5::jsonb, $6::timestamptz)",
	    {std::to_string(tokens.auth_epoch), random_uuid(), user.id, hash_refresh_token(tokens.refresh_token),
	     lapilli::json::stringify(authentication), expires_at});
	Json u = Json::object();
	u["id"] = user.id;
	u["displayName"] = nullable_str(user.display_name);
	u["email"] = nullable_str(user.email);
	u["role"] = tokens.role;
	Json out = Json::object();
	out["accessToken"] = tokens.access_token;
	out["refreshToken"] = tokens.refresh_token;
	out["authEpoch"] = tokens.auth_epoch;
	out["userId"] = user.id;
	out["user"] = std::move(u);
	return out;
}

Json parse_mfa_input(const Json& body) {
	const auto invalid = [] { return AppError(400, "Invalid MFA request"); };
	if (!body.is_object()) throw invalid();
	for (const auto& [k, v] : body.items()) {
		std::size_t max = 0;
		if (k == "mfaToken" || k == "managementToken") max = 128;
		else if (k == "code") max = 32;
		else if (k == "password") max = 1024;
		else if (k == "method") {
			if (!(v == "totp" || v == "email" || v == "onsite")) throw invalid();
			continue;
		} else {
			throw invalid();
		}
		if (!v.is_string() || lapilli::text::js_length(v.get_ref<const std::string&>()) > max) throw invalid();
	}
	return body;
}

std::string require_mfa_method(const Json& input) {
	const auto it = input.find("method");
	if (it == input.end()) throw AppError(400, "MFA method is required");
	return it->get<std::string>();
}

Json handle_mfa_route(MfaDeps& d, const std::string& action, const Json& body, const std::string& auth_header,
                      const std::string& action_proof) {
	const Json p = parse_mfa_input(body);
	const std::string mfa_token = str_or_empty(p, "mfaToken");
	if (action == "send-code") {
		send_mfa_challenge_code(d, mfa_token, require_mfa_method(p), "rest");
		return Json{{"sent", true}};
	}
	if (action == "onsite/start") return start_onsite(d, mfa_token);
	if (action == "verify") {
		return verify_mfa_challenge(d, mfa_token, require_mfa_method(p), str_or_empty(p, "code"), "rest", std::nullopt, std::nullopt,
		                            [&](const MfaUser& u, io::Database& tx, const Json& a) { return issue_mfa_login(d, u, tx, a); });
	}
	const MfaActor actor = require_actor(d, auth_header, action_proof);
	const std::string management = str_or_empty(p, "managementToken");
	if (action == "status") return mfa_status(d, actor.user_id);
	if (action == "manage/begin") {
		const auto it = p.find("password");
		return begin_mfa_management(d, actor, it == p.end() ? std::nullopt : std::optional<std::string>(it->get<std::string>()));
	}
	if (action == "manage/verify") {
		return verify_mfa_challenge(d, mfa_token, require_mfa_method(p), str_or_empty(p, "code"), "manage",
		                            http_action_binding(actor.token), std::nullopt,
		                            [&](const MfaUser& u, io::Database&, const Json&) {
			                            if (u.id != actor.user_id) throw AppError(403, "MFA user mismatch");
			                            return issue_management(d, u, actor);
		                            });
	}
	if (action == "manage/send-code") {
		send_mfa_challenge_code(d, mfa_token, require_mfa_method(p), "manage", http_action_binding(actor.token));
		return Json{{"sent", true}};
	}
	if (action == "totp/setup") return setup_totp(d, actor, management);
	if (action == "email/setup") {
		setup_email_mfa(d, actor, management);
		return Json{{"sent", true}};
	}
	if (action == "totp/enable" || action == "totp/disable" || action == "email/enable" || action == "email/disable") {
		const std::string method = action.starts_with("totp/") ? "totp" : "email";
		change_mfa_factor(d, actor, management, method, action.ends_with("/enable"), str_or_empty(p, "code"));
		return Json{{"updated", true}};
	}
	throw AppError(404, "Unknown MFA action");
}

MfaHttpReply run_mfa_route(MfaDeps& d, const std::string& action, bool post, const std::string& body, const std::string& auth_header,
                           const std::string& action_proof, const std::optional<std::string>& ip) {
	try {
		Json input = Json::object();
		if (post) {
			const auto parsed = lapilli::json::try_parse(body.empty() ? std::string("{}") : body);
			if (!parsed) throw AppError(400, "Invalid JSON");
			input = *parsed;
		}
		limit_mfa(d.redis, "http:" + core::rate_limit_subject(ip), 60, 60);
		return MfaHttpReply{200, handle_mfa_route(d, action, input, auth_header, action_proof)};
	} catch (const AppError& err) {
		// 段階 3 へ回した部分 (501) は文言をそのまま返す。
		if (err.status() == 501) return MfaHttpReply{501, Json{{"error", err.what()}}};
		const ClassifiedError c = classify_error(err, d.config.is_development);
		return MfaHttpReply{c.status, Json{{"error", c.message}}};
	} catch (const std::exception& err) {
		// DB・暗号・送信の内部の誤りは、秘密・SQL の値・送信先を出さない。
		std::cerr << ("[http] auth/mfa/" + action + " 503: " + err.what() + "\n") << std::flush;
		return MfaHttpReply{503, Json{{"error", "MFA is temporarily unavailable"}}};
	}
}

std::string verification_code() { return random_six_digits(); }
} // namespace cr::app

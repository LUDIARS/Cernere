#include "app/session_store.hpp"

#include <algorithm>
#include <cmath>

#include "core/jwt.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"

namespace cr::app {

namespace {

// INCR と EXPIRE を 1 本に (redis.ts の RATE_LIMIT_LUA と同じ文字列)。
const std::string rate_limit_lua = R"(
local c = redis.call('INCR', KEYS[1])
if c == 1 then
  redis.call('EXPIRE', KEYS[1], ARGV[1])
end
return c
)";

lapilli::json::JsonLimits stored_limits() {
	lapilli::json::JsonLimits limits;
	limits.max_bytes = 256 * 1024;
	limits.max_depth = 32;
	return limits;
}

} // namespace

std::string random_uuid() {
	std::string b = lapilli::crypto::random_bytes(16);
	b[6] = static_cast<char>((static_cast<unsigned char>(b[6]) & 0x0F) | 0x40);
	b[8] = static_cast<char>((static_cast<unsigned char>(b[8]) & 0x3F) | 0x80);
	const std::string hex = lapilli::crypto::to_hex(b);
	return hex.substr(0, 8) + "-" + hex.substr(8, 4) + "-" + hex.substr(12, 4) + "-" + hex.substr(16, 4) + "-" + hex.substr(20, 12);
}

Json UserFullState::to_json() const {
	Json j = Json::object();
	j["userId"] = user_id;
	j["sessionId"] = session_id;
	j["state"] = state;
	j["modules"] = modules;
	if (std::floor(last_ping_at) == last_ping_at && std::fabs(last_ping_at) < 9.0e15) {
		j["lastPingAt"] = static_cast<std::int64_t>(last_ping_at);
	} else {
		j["lastPingAt"] = last_ping_at;
	}
	return j;
}

std::optional<UserFullState> UserFullState::from_json(const Json& j) {
	if (!j.is_object()) return std::nullopt;
	UserFullState s;
	if (auto it = j.find("userId"); it != j.end() && it->is_string()) s.user_id = it->get<std::string>();
	if (auto it = j.find("sessionId"); it != j.end() && it->is_string()) s.session_id = it->get<std::string>();
	if (auto it = j.find("state"); it != j.end() && it->is_string()) s.state = it->get<std::string>();
	if (auto it = j.find("modules"); it != j.end()) s.modules = *it;
	if (auto it = j.find("lastPingAt"); it != j.end() && it->is_number()) s.last_ping_at = lapilli::json::js_number_value(*it);
	return s;
}

std::int64_t session_expiry(std::optional<std::int64_t> requested_ms, const Json& token_exp, std::int64_t now_ms) {
	std::int64_t best = now_ms + session_ttl_secs * 1000;
	if (requested_ms) best = std::min(best, *requested_ms);
	if (token_exp.is_number()) {
		const double exp = lapilli::json::js_number_value(token_exp);
		if (std::isfinite(exp)) best = std::min(best, static_cast<std::int64_t>(exp * 1000));
	}
	return best;
}

void SessionStore::put_session(const std::string& id, const std::string& user_id, std::int64_t requested_expiry_ms,
                               const std::string& access_token) {
	const std::int64_t now = core::now_ms();
	const Json authorization = verify_user_token(db_, config_, access_token, now / 1000);
	if (authorization.at("sub").get<std::string>() != user_id) throw std::runtime_error("Session user mismatch");
	const Json exp = authorization.contains("exp") ? authorization.at("exp") : Json();
	const std::int64_t expires_at = session_expiry(requested_expiry_ms, exp, now);
	// Math.max(1, Math.ceil((expiresAtMs - Date.now()) / 1000))
	const std::int64_t remaining = expires_at - now;
	const std::int64_t ttl = std::max<std::int64_t>(1, remaining <= 0 ? 0 : (remaining + 999) / 1000);
	Json value = Json::object();
	value["id"] = id;
	value["userId"] = user_id;
	value["expiresAt"] = core::to_iso8601(expires_at);
	value["accessToken"] = access_token;
	value["authorization"] = authorization;
	value["authenticationVersion"] = 3;
	redis_.set_ex("session:" + id, lapilli::json::stringify(value), ttl);
}

std::optional<RedisSession> SessionStore::get_session(const std::string& id) {
	const auto raw = redis_.get("session:" + id);
	if (!raw) return std::nullopt;
	auto doc = lapilli::json::try_parse(*raw, stored_limits());
	if (!doc || !doc->is_object()) return std::nullopt;
	const Json& j = *doc;
	const auto version = j.find("authenticationVersion");
	const auto auth = j.find("authorization");
	const auto user = j.find("userId");
	const auto expires = j.find("expiresAt");
	if (version == j.end() || !version->is_number() || lapilli::json::js_number_value(*version) != 3) return std::nullopt;
	if (auth == j.end() || !auth->is_object() || user == j.end() || !user->is_string()) return std::nullopt;
	if (!auth->contains("sub") || (*auth)["sub"] != *user) return std::nullopt;
	if (expires == j.end() || !expires->is_string()) return std::nullopt;
	const auto expires_ms = core::parse_iso8601(expires->get_ref<const std::string&>());
	if (!expires_ms || *expires_ms <= core::now_ms()) return std::nullopt;
	// 失効 (Revoked) だけを無効なセッションとして扱い、DB の障害はそのまま投げる。
	// 保存した authorization は putSession で検査済みの claims だが、形をもう一度確かめてから照合する。
	try {
		core::jwt::check_user_access_claims(*auth);
		assert_user_session_current(db_, config_, *auth);
	} catch (const Revoked&) {
		return std::nullopt;
	} catch (const core::jwt::JwtError&) {
		return std::nullopt;
	}
	RedisSession s;
	s.id = j.value("id", id);
	s.user_id = user->get<std::string>();
	s.expires_at = expires->get<std::string>();
	s.access_token = j.value("accessToken", "");
	s.authorization = *auth;
	return s;
}

void SessionStore::delete_session(const std::string& id) { redis_.del({"session:" + id}); }

void SessionStore::set_user_state(const UserFullState& state) {
	redis_.set_ex("ustate:" + state.user_id, lapilli::json::stringify(state.to_json()), session_ttl_secs);
}

std::optional<UserFullState> SessionStore::get_user_state(const std::string& user_id) {
	const auto raw = redis_.get("ustate:" + user_id);
	if (!raw) return std::nullopt;
	auto doc = lapilli::json::try_parse(*raw, stored_limits());
	if (!doc) return std::nullopt;
	return UserFullState::from_json(*doc);
}

void SessionStore::update_user_state_field(const std::string& user_id, const std::string& state) {
	if (auto current = get_user_state(user_id)) {
		current->state = state;
		set_user_state(*current);
	}
}

void SessionStore::update_last_ping(const std::string& user_id, double ts) {
	if (auto current = get_user_state(user_id)) {
		current->last_ping_at = ts;
		set_user_state(*current);
	}
}

void SessionStore::check_rate_limit(const std::string& key, std::int64_t max_requests, std::int64_t window_secs) {
	const auto r = redis_.eval(rate_limit_lua, {"ratelimit:" + key}, {std::to_string(window_secs)});
	if (r.integer > max_requests) throw AppError(429, "Rate limit exceeded. Please try again later.");
}

bool SessionStore::is_rate_limited(const std::string& key, std::int64_t max_requests) {
	const auto raw = redis_.get("ratelimit:" + key);
	std::int64_t count = 0;
	if (raw) {
		try {
			count = std::stoll(*raw);
		} catch (const std::exception&) {
			count = 0;
		}
	}
	return count >= max_requests;
}

void SessionStore::record_rate_limit_hit(const std::string& key, std::int64_t window_secs) {
	redis_.eval(rate_limit_lua, {"ratelimit:" + key}, {std::to_string(window_secs)});
}

std::optional<SessionStore::WsAuth> SessionStore::resolve_ws_auth(const std::optional<std::string>& token,
                                                                   const std::optional<std::string>& session_id) {
	if (session_id && !session_id->empty()) {
		if (auto s = get_session(*session_id)) return WsAuth{s->user_id, s->id};
	}
	if (token && !token->empty()) {
		try {
			const Json claims = verify_user_token(db_, config_, *token, core::now_ms() / 1000);
			const std::string id = random_uuid();
			const std::string user = claims.at("sub").get<std::string>();
			put_session(id, user, core::now_ms() + session_ttl_secs * 1000, *token);
			return WsAuth{user, id};
		} catch (const Revoked&) {
			return std::nullopt;
		}
	}
	return std::nullopt;
}

} // namespace cr::app

// Domain: session-lifecycle
// @spec Cernere セキュリティ設計書 / 5. Redis ステート管理
#pragma once
// Redis 上のセッションと利用者の状態 (server/src/redis.ts)。JSON の形は Node 版と同じなので、
// 並行稼働中は Node 版と C++ 版が互いのセッションを読める。

#include <functional>
#include <cstdint>
#include <optional>
#include <string>

#include "app/config.hpp"
#include "app/user_session.hpp"
#include "io/pg.hpp"
#include "io/redis.hpp"

namespace cr::app {

inline constexpr std::int64_t session_ttl_secs = 7LL * 24 * 60 * 60;

struct RedisSession {
	std::string id;
	std::string user_id;
	std::string expires_at; // ISO 8601
	std::string access_token;
	Json authorization;     // verifyToken の claims
};

struct UserFullState {
	std::string user_id;
	std::string session_id;
	std::string state = "logged_in"; // none | logged_in | session_expired
	Json modules = Json::array();
	double last_ping_at = 0;

	[[nodiscard]] Json to_json() const;
	static std::optional<UserFullState> from_json(const Json& j);
};

/** sessionExpiry: 要求された期限・token の exp・今 + 7 日の最小。 */
std::int64_t session_expiry(std::optional<std::int64_t> requested_ms, const Json& token_exp, std::int64_t now_ms);

class SessionStore {
public:
	SessionStore(io::Redis& redis, io::Database& db, const Config& config) : redis_(redis), db_(db), config_(config) {}

	/** putSession: access token を検証し、寿命を token の exp で打ち切って保存する。 */
	void put_session(const std::string& id, const std::string& user_id, std::int64_t requested_expiry_ms,
	                 const std::string& access_token);
	/** getSession: 無い・旧形式・期限切れ・失効なら nullopt。DB 障害 (io::DbError) はそのまま投げる。 */
	std::optional<RedisSession> get_session(const std::string& id);
	void delete_session(const std::string& id);

	void set_user_state(const UserFullState& state);
	std::optional<UserFullState> get_user_state(const std::string& user_id);
	/**
	 * 接続が切れた利用者を session_expired にする。still_online が真の間は変えない。
	 * 切断と同時に始まった接続の記録を、読んでから書くまでの間に上書きしない。
	 */
	void expire_user_state(const std::string& user_id, const std::function<bool()>& still_online);
	void update_last_ping(const std::string& user_id, double ts);

	/** checkRateLimit: 上限を超えたら AppError(429)。 */
	void check_rate_limit(const std::string& key, std::int64_t max_requests, std::int64_t window_secs);
	bool is_rate_limited(const std::string& key, std::int64_t max_requests);
	void record_rate_limit_hit(const std::string& key, std::int64_t window_secs);

	/** resolveWsAuth (ws/auth.ts): session_id を先に、無ければ JWT で新しいセッションを作る。どちらもダメなら nullopt。 */
	struct WsAuth {
		std::string user_id;
		std::string session_id;
	};
	std::optional<WsAuth> resolve_ws_auth(const std::optional<std::string>& token, const std::optional<std::string>& session_id);

	io::Redis& redis() { return redis_; }

private:
	/** 記録が from のままなら to に替える。 */
	bool replace_user_state(const std::string& user_id, const std::string& from, const std::string& to);

	io::Redis& redis_;
	io::Database& db_;
	const Config& config_;
};

/** crypto.randomUUID() (v4、RAND_bytes)。 */
std::string random_uuid();

/**
 * 記録の中で接続を見分ける短い印。ログと operation_logs の session_id に書く。
 * 番号の SHA-256 の先頭 12 文字 (小文字の 16 進)。
 */
std::string session_log_label(const std::string& session_id);

} // namespace cr::app

// Domain: authentication
// @implements SPEC-GOOGLE-OIDC-VERIFICATION
// @implements SPEC-ENTERPRISE-ASSERTION
#pragma once
// 外部の発行者の署名鍵 (JWKS) の取得とキャッシュ (auth/google-signing-keys.ts・auth/edge-jwks.ts)。
//
// 取得先は固定 (Google) か、管理者が登録した team domain から決める。token の中身で宛先を選ばない。
// 未知の kid を送り続けて問い合わせを増やせないよう、取り直しは 1 分に 1 回まで。
// Thread-safety: thread-safe。同じ発行者への取得は同時に 1 本だけで、待っていた側はその結果を使う。

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "app/outbound.hpp"
#include "core/rsa.hpp"

namespace cr::app {

using KeySet = std::map<std::string, core::rsa::Key>;

/** Google の鍵。期限切れの鍵は使わず、取れなければ 503。 */
class GoogleSigningKeys {
public:
	/** 無い kid は AppError(401)、鍵を確かめられないときは AppError(503)。 */
	core::rsa::Key get(const Outbound& fetch, const std::string& kid, std::int64_t now_ms);

private:
	struct Cached {
		KeySet keys;
		std::int64_t expires_at = 0;
	};
	std::optional<core::rsa::Key> fresh(const std::string& kid, std::int64_t now_ms);

	std::mutex state_mutex_;
	std::mutex fetch_mutex_; // state_mutex_ より先に取る
	std::shared_ptr<const Cached> cached_;
	std::uint64_t generation_ = 0; // 取得に成功した回数
	std::int64_t retry_after_ = 0;
};

/** Cloudflare Access の team ごとの鍵。取得に失敗したら手元の鍵で続け、それも無ければ nullopt (呼び出し側が拒否する)。 */
class EdgeSigningKeys {
public:
	/** allow_stale が false なら、期限 (6 時間) の切れた鍵は使わない。 */
	std::optional<core::rsa::Key> get(const Outbound& fetch, const std::string& team_domain, const std::string& kid,
	                                  std::int64_t now_ms, bool allow_stale = true);

private:
	struct Team {
		std::mutex state, fetch; // fetch を先に取る
		std::shared_ptr<const KeySet> keys;
		std::int64_t fetched_at = 0;
		std::int64_t last_attempt = 0;
		std::uint64_t attempts = 0;
	};
	std::mutex mutex_;
	std::map<std::string, std::shared_ptr<Team>> teams_;
};

} // namespace cr::app

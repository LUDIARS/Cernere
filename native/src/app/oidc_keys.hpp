// Domain: oidc-provider
// @spec OIDC Provider (Cernere を IdP とする OpenID Connect) / 1. 採用フロー / 署名 / 1.1 署名鍵の解決とローテーション
#pragma once
// OIDC の id_token の署名鍵 (RS256) と JWKS (auth/oidc-keys.ts・auth/oidc-key-repository.ts)。
//
// 鍵は 環境変数 → DB (oidc_signing_keys) の順に決め、DB に無ければ作って保存する。
// DB の鍵ストアが使えない (CERNERE_SECRET_KEY が無いなど) ときは警告して OIDC だけを無効にする。
// Thread-safety: thread-safe (起動時に load したあと変えない)。

#include <optional>
#include <string>
#include <vector>

#include "app/config.hpp"
#include "io/pg.hpp"
#include "lapilli/json.hpp"

namespace cr::app {

class OidcKeys {
public:
	/** 無効 (どの経路も 503 oidc_disabled)。 */
	OidcKeys() = default;
	/** 設定と DB から決める。警告と結果は 1 行ずつ log へ。DB の障害は無効として返す。 */
	static OidcKeys load(io::Database& db, const Config& config, bool require_current = false);

	[[nodiscard]] bool enabled() const { return signing_.has_value(); }
	/** {"keys":[…]}。先頭が現行の鍵、後ろは移行の間だけ検証に使う旧い鍵。 */
	[[nodiscard]] lapilli::json::Json jwks() const;
	/** getOidcKeyStatus。 */
	[[nodiscard]] lapilli::json::Json status() const;
	/** signIdToken。無効なら std::logic_error。 */
	[[nodiscard]] std::string sign(const lapilli::json::Json& claims, std::int64_t now_secs, std::int64_t ttl_secs) const;

private:
	struct Entry {
		std::string kid;
		core::rsa::Key key;
	};
	std::optional<Entry> signing_;
	std::vector<Entry> previous_;
};

} // namespace cr::app

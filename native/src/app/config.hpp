// Domain: configuration-secrets
// @spec Cernere 設定キー リファレンス
#pragma once
// サーバの設定 (server/src/config.ts と lib/env-bootstrap.ts の段階 1 で使う部分)。名前・既定値は Node 版と同じ。

#include <cstdint>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "core/env.hpp"
#include "core/paseto_keys.hpp"
#include "core/rsa.hpp"
#include "core/secret_box.hpp"

namespace cr::app {

/** NODE_ENV などから決まる、開発時の緩い規則を使うか。 */
bool read_is_development(const core::EnvSource& env);

/** workload 専用の TLS の待受 (CERNERE_TLS_CERT_FILE・CERNERE_TLS_KEY_FILE・CERNERE_WORKLOAD_TLS_PORT)。 */
struct WorkloadTls {
	std::string cert_file, key_file;
	int port = 0;
};
/** 3 つとも無ければ nullopt。一部だけ・不正なポート・ふつうの待受と同じポートは ConfigError。 */
std::optional<WorkloadTls> read_workload_tls(const core::EnvSource& env, int listen_port);

/** サービス間の接続の受け口 (CERNERE_SERVICE_LINK_KEY・_PORT・_HOST)。 */
struct ServiceLinkConfig {
	/** 自分の鍵 (Ed25519、PEM)。秘匿値。 */
	std::string private_key_pem;
	/** 別の PC から受ける port。無ければ同じ PC からだけ受ける。 */
	std::optional<int> port;
	/** 別の PC から受けるアドレス。空なら LISTEN_HOST の先頭。 */
	std::string host{};
};
/** 鍵が無ければ nullopt (受け口を開かない)。鍵の無い port、port の無い host、不正な値、ほかの待受と同じ port は ConfigError。 */
std::optional<ServiceLinkConfig> read_service_link(const core::EnvSource& env, int listen_port, const std::optional<WorkloadTls>& workload);

/** 画面を配る待受 (CERNERE_SCREEN_PORT・_HOST)。 */
struct ScreenConfig {
	int port = 0;
	/** 既定は 127.0.0.1 (外からは cloudflared だけが来る)。 */
	std::string host = "127.0.0.1";
};
/** port が無ければ nullopt (画面を配らない)。port の無い host、不正な値、ほかの待受と同じ port は ConfigError。 */
std::optional<ScreenConfig> read_screens(const core::EnvSource& env, const std::vector<int>& taken_ports);

/** GLab の在籍管理 (CERNERE_GLAB_*)。GitHub の値が 1 つでも欠けていれば、記録だけ行い反映は保留する。 */
struct GlabConfig {
	struct Github {
		std::string org, app_id, installation_id, private_key_pem, webhook_secret, student_team, alumni_team;
	};
	std::string organization_id;
	std::optional<Github> github;
};
/** 組織の ID が無い・UUID でないなら nullopt (機能ごと無効)。 */
std::optional<GlabConfig> read_glab_config(const core::EnvSource& env);

struct Config {
	std::string database_url;
	std::string redis_url;
	std::optional<int> redis_db;
	int listen_port = 8080;
	/** 空 = 全インターフェース (Node 版と同じ)。 */
	std::vector<std::string> listen_hosts;
	std::string frontend_url;
	std::string rp_name = "Cernere";
	std::string rp_id = "localhost";
	std::vector<std::string> webauthn_origins{"http://localhost:5173"};
	bool legacy_frame_policy = false;
	std::string jwt_secret;
	std::set<std::string> trusted_proxies;
	bool device_sessions_enabled = false;
	struct DeviceKeys { std::string id, verify, rotate, master{}; };
	std::optional<DeviceKeys> device_keys;
	struct RecoveryKey { std::string id, key; };
	std::optional<RecoveryKey> recovery_key;
	bool is_production = false;
	bool is_development = true;
	/** このプロセスが名乗る版。EXCUBITOR_SERVICE_VERSION → CERNERE_VERSION。どちらも無ければ unknown。 */
	std::string version = "unknown";
	/** PASETO の鍵 (CERNERE_PASETO_*)。無ければ PASETO は無効 (HS256 だけで動く)。 */
	std::optional<core::paseto::Keyset> paseto;
	// One explicitly approved physical site and existing account/organization. Never inferred from an admin role.
	struct ConcordiaBind { std::string user, organization, site; };
	std::optional<ConcordiaBind> concordia_bind;
	/** CERNERE_SECRET_KEY (secret-box)。無ければ暗号化した値を読み書きする機能は失敗する (Node 版と同じく fail-closed)。 */
	std::optional<core::secret_box::Key> secret_key;
	// SES only. A sender must be configured explicitly. Portus resolves credentials on demand.
	/** CERNERE_PUBLIC_URL (末尾の / なし)。外から見えるこのサーバの URL。 */
	std::string public_url = "http://localhost:8080";
	/** OIDC の iss と discovery の基準 (既定は public_url)。 */
	std::string oidc_issuer = "http://localhost:8080";
	/** CERNERE_OIDC_* の鍵。秘密鍵が無ければ DB の鍵を使う (app/oidc_keys)。 */
	struct OidcKeyConfig {
		bool enabled = true; // CERNERE_OIDC_MODE=off で false
		std::optional<core::rsa::Key> signing;
		std::string kid = "oidc-1";
		std::vector<std::pair<std::string, core::rsa::Key>> previous;
	};
	OidcKeyConfig oidc_keys;
	/** MCP client の自己登録を許す redirect の host (CERNERE_MCP_DCR_ALLOWED_HOSTS、無ければ既定の一覧)。 */
	std::set<std::string> mcp_dcr_hosts{"claude.ai", "chatgpt.com", "localhost", "127.0.0.1"};
	/** アカウント連携に使う外部の OAuth client (GITHUB_* / GOOGLE_* / DISCORD_*)。id か secret が空なら、その事業者は使えない。 */
	struct OAuthClient {
		std::string client_id;
		std::string client_secret;
		std::string redirect_uri;
		[[nodiscard]] bool configured() const { return !client_id.empty() && !client_secret.empty(); }
	};
	OAuthClient github{{}, {}, "http://localhost:8080/auth/github/callback"};
	OAuthClient google{{}, {}, "http://localhost:8080/auth/google/callback"};
	OAuthClient discord{{}, {}, "http://localhost:8080/auth/discord/callback"};
	/** GOOGLE_OIDC_HOSTED_DOMAINS (カンマ区切り)。使うときに形を確かめる。 */
	std::string google_hosted_domains;
	/** ログイン通知の DM を送る Bot (CERNERE_DISCORD_ALERT_BOT_TOKEN)。無ければ Discord へは送れない。 */
	std::string discord_alert_bot_token;
	std::optional<GlabConfig> glab;
	std::optional<WorkloadTls> workload_tls;
	std::optional<ServiceLinkConfig> service_link;
	std::optional<ScreenConfig> screens;
};

/** 環境変数から読む。足りない・不正なら core::ConfigError (起動を拒否する)。 */
Config load_config(const core::EnvSource& env);

/** REDIS_DB (redis-db.ts): 未設定・空なら nullopt、0〜15 以外は ConfigError。 */
std::optional<int> read_redis_db(const core::EnvSource& env);

} // namespace cr::app

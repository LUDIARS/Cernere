#pragma once
// サーバの設定 (server/src/config.ts と lib/env-bootstrap.ts の段階 1 で使う部分)。名前・既定値は Node 版と同じ。

#include <cstdint>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/env.hpp"
#include "core/paseto_keys.hpp"
#include "core/secret_box.hpp"

namespace cr::app {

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
	std::string version = "0.2.0";
	/** PASETO の鍵 (CERNERE_PASETO_*)。無ければ PASETO は無効 (HS256 だけで動く)。 */
	std::optional<core::paseto::Keyset> paseto;
	/** CERNERE_SECRET_KEY (secret-box)。無ければ暗号化した値を読み書きする機能は失敗する (Node 版と同じく fail-closed)。 */
	std::optional<core::secret_box::Key> secret_key;
	// メール (auth/mailer.ts・auth/mfa-mail.ts)。AWS_SES_ENABLED なら SES、それ以外は SMTP。
	bool aws_ses_enabled = false;
	std::string aws_region = "ap-northeast-1";
	std::string aws_ses_from_email = "noreply@example.com";
	std::string smtp_host = "localhost";
	int smtp_port = 1025;
	std::string smtp_user;
	std::string smtp_pass;
	std::string mail_from = "noreply@cernere.local";
	/** isMfaMailConfigured: 送り元を env で明示したときだけ true (既定値では送らない)。 */
	bool mfa_mail_configured = false;
};

/** 環境変数から読む。足りない・不正なら core::ConfigError (起動を拒否する)。 */
Config load_config(const core::EnvSource& env);

/** REDIS_DB (redis-db.ts): 未設定・空なら nullopt、0〜15 以外は ConfigError。 */
std::optional<int> read_redis_db(const core::EnvSource& env);

} // namespace cr::app

#include "app/config.hpp"

#include "core/client_ip.hpp"
#include "lapilli/text.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/url.hpp"

namespace cr::app {

namespace {

std::string app_env(const core::EnvSource& env) {
	for (const char* key : {"CERNERE_ENV", "APP_ENV", "NODE_ENV"}) {
		if (auto v = env(key)) return *v;
	}
	return "";
}

} // namespace

std::optional<int> read_redis_db(const core::EnvSource& env) {
	const auto raw = env("REDIS_DB");
	if (!raw) return std::nullopt;
	const std::string value = lapilli::text::js_trim(*raw);
	if (value.empty()) return std::nullopt;
	if (value.size() > 2 || value.find_first_not_of("0123456789") != std::string::npos || std::stoi(value) > 15) {
		throw core::ConfigError("REDIS_DB must be an integer between 0 and 15");
	}
	return std::stoi(value);
}

Config load_config(const core::EnvSource& env) {
	Config c;
	const std::string e = app_env(env);
	c.is_production = e == "production" || e == "prod";
	c.is_development = !c.is_production && (e.empty() || e == "development" || e == "dev");
	c.device_sessions_enabled = core::env_bool(env, "CERNERE_DEVICE_SESSIONS_ENABLED");
	c.database_url = core::env_string(env, "DATABASE_URL", std::string("postgres://cernere:cernere@localhost:5432/cernere"));
	c.redis_url = core::env_string(env, "REDIS_URL", std::string("redis://127.0.0.1:6379"));
	c.redis_db = read_redis_db(env);
	c.listen_port = static_cast<int>(core::env_int(env, "LISTEN_PORT", 8080, 1, 65535));
	c.frontend_url = core::env_string(env, "FRONTEND_URL", std::string("http://localhost:5173"));
	const auto frontend = lapilli::url::parse(c.frontend_url);
	c.rp_name = core::env_string(env, "WEBAUTHN_RP_NAME", core::env_string(env, "APP_NAME", "Cernere"));
	c.rp_id = core::env_string(env, "WEBAUTHN_RP_ID", frontend ? frontend->hostname : "localhost");
	c.webauthn_origins.clear();
	for (const auto& raw : lapilli::text::split(core::env_string(env, "WEBAUTHN_ORIGINS", c.frontend_url), ',')) {
		auto origin = lapilli::text::js_trim(raw);
		if (!origin.empty()) c.webauthn_origins.push_back(origin);
	}
	c.legacy_frame_policy = env("CERNERE_WEBAUTHN_LEGACY_FRAME_POLICY") == "true";
	// JWT_SECRET はフォールバック無し (config.ts の jwtSecret getter / assertRuntimeSecrets と同じ)。
	const auto secret = env("JWT_SECRET");
	if (!secret || secret->empty()) {
		throw core::ConfigError("JWT_SECRET must be set (no fallback). Provide it via env or Excubitor Vault injection.");
	}
	c.jwt_secret = *secret;
	try {
		c.trusted_proxies = core::read_trusted_proxies(env("CERNERE_TRUSTED_PROXIES").value_or(""));
		c.listen_hosts = core::read_listen_hosts(env("LISTEN_HOST").value_or(""));
	} catch (const std::invalid_argument& err) {
		throw core::ConfigError(err.what());
	}
	if (c.is_production && c.listen_hosts.empty()) throw core::ConfigError("LISTEN_HOST must be set in production");
	const auto recovery_id = env("CERNERE_RECOVERY_CODE_KEY_ID");
	const auto recovery_key = env("CERNERE_RECOVERY_CODE_KEY");
	if (recovery_id || recovery_key) {
		auto key = lapilli::crypto::base64url_decode(recovery_key.value_or(""));
		if (!key || key->size() != 32 || !recovery_id || recovery_id->empty())
			throw core::ConfigError("Recovery codes require a 32-byte CERNERE_RECOVERY_CODE_KEY and CERNERE_RECOVERY_CODE_KEY_ID");
		c.recovery_key = Config::RecoveryKey{*recovery_id, std::move(*key)};
	}
	if (c.device_sessions_enabled) {
		const auto id = env("CERNERE_AUTH_SESSION_KEY_ID").value_or("");
		const auto master = lapilli::crypto::base64url_decode(env("CERNERE_AUTH_SESSION_KEY").value_or(""));
		if (!master || master->size() != 32 || id.empty())
			throw core::ConfigError("Device sessions require a 32-byte CERNERE_AUTH_SESSION_KEY and CERNERE_AUTH_SESSION_KEY_ID");
		// HKDF-SHA256, L=32 (session-keys.ts)
		using lapilli::crypto::hmac_sha256;
		const auto prk = hmac_sha256("cernere/session/v1", *master);
		c.device_keys = Config::DeviceKeys{id, hmac_sha256(prk, "device/verify\x01"), hmac_sha256(prk, "device/rotate\x01"), *master};
	}
	if (auto v = env("CERNERE_VERSION")) c.version = *v;
	try {
		c.paseto = core::paseto::load_keys(env);
	} catch (const std::runtime_error& err) {
		throw core::ConfigError(err.what());
	}
	c.secret_key = core::secret_box::load_key(env);
	c.aws_region = core::env_string(env, "AWS_REGION", std::string("ap-northeast-1"));
	c.aws_ses_enabled = core::env_bool(env, "AWS_SES_ENABLED");
	c.aws_ses_from_email = core::env_string(env, "AWS_SES_FROM_EMAIL", std::string("noreply@example.com"));
	c.smtp_host = core::env_string(env, "CERNERE_SMTP_HOST", std::string("localhost"));
	c.smtp_port = static_cast<int>(core::env_int(env, "CERNERE_SMTP_PORT", 1025, 1, 65535));
	c.smtp_user = core::env_string(env, "CERNERE_SMTP_USER", std::string());
	c.smtp_pass = core::env_string(env, "CERNERE_SMTP_PASS", std::string());
	c.mail_from = core::env_string(env, "CERNERE_MAIL_FROM", std::string("noreply@cernere.local"));
	const auto set = [&](const char* k) { const auto v = env(k); return v && !v->empty(); };
	c.mfa_mail_configured = c.aws_ses_enabled ? set("AWS_SES_FROM_EMAIL") : (set("CERNERE_SMTP_HOST") && set("CERNERE_MAIL_FROM"));
	return c;
}

} // namespace cr::app

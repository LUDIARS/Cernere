#include "app/config.hpp"

#include "core/client_ip.hpp"
#include "lapilli/text.hpp"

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
	// 端末セッション (Device Credential) は段階 2 で移す。それまでは有効化された構成で起動しない
	// (検証できない端末セッションを黙って通さない・黙って落とさない)。
	if (c.device_sessions_enabled) {
		throw core::ConfigError("CERNERE_DEVICE_SESSIONS_ENABLED is not supported by this server build yet (PORTING.md §5)");
	}
	if (auto v = env("CERNERE_VERSION")) c.version = *v;
	try {
		c.paseto = core::paseto::load_keys(env);
	} catch (const std::runtime_error& err) {
		throw core::ConfigError(err.what());
	}
	c.secret_key = core::secret_box::load_key(env);
	return c;
}

} // namespace cr::app

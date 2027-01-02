// Domain: configuration-secrets
// @spec Cernere 設定キー リファレンス
#include "app/config.hpp"
#include "app/service_connect.hpp"

#include <algorithm>
#include <regex>

#include "app/input_uuid.hpp"

#include "core/client_ip.hpp"
#include "core/integer.hpp"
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

std::string without_trailing_slash(std::string url) {
	while (!url.empty() && url.back() == '/') url.pop_back();
	return url;
}

// decodeKeyEnv (oidc-keys.ts): PEM そのもの、または PEM を base64 にしたもの。
std::string key_pem(const std::string& raw) {
	const std::string text = lapilli::text::js_trim(raw);
	if (text.find("-----BEGIN") != std::string::npos) return text;
	// Node の Buffer と同じく、改行で折り返したものと詰め文字の無いものも読む。
	std::string encoded;
	for (const char c : text) {
		if (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != '=') encoded += c;
	}
	encoded.append((4 - encoded.size() % 4) % 4, '=');
	auto pem = lapilli::crypto::base64_decode(encoded);
	if (!pem) throw core::rsa::RsaError("must be a PEM or its base64");
	return std::move(*pem);
}

// 値そのものは文言に出さない (秘密鍵が混ざり得る)。
Config::OidcKeyConfig load_oidc_keys(const core::EnvSource& env) {
	Config::OidcKeyConfig keys;
	const std::string mode = lapilli::text::ascii_lower(lapilli::text::js_trim(env("CERNERE_OIDC_MODE").value_or("")));
	if (mode == "off") {
		keys.enabled = false;
		return keys;
	}
	if (!mode.empty() && mode != "auto") throw core::ConfigError("CERNERE_OIDC_MODE must be \"auto\" or \"off\"");
	keys.kid = core::env_string(env, "CERNERE_OIDC_KID", std::string("oidc-1"));
	if (const auto raw = env("CERNERE_OIDC_PRIVATE_KEY"); raw && !raw->empty()) {
		try {
			keys.signing = core::rsa::Key::private_from_pem(key_pem(*raw));
		} catch (const core::rsa::RsaError& err) {
			throw core::ConfigError(std::string("CERNERE_OIDC_PRIVATE_KEY: ") + err.what());
		}
	}
	for (const auto& entry : lapilli::text::split(env("CERNERE_OIDC_PREVIOUS_PUBLIC_KEYS").value_or(""), ',')) {
		const std::string text = lapilli::text::js_trim(entry);
		if (text.empty()) continue;
		const auto colon = text.find(':');
		const std::string kid = colon == std::string::npos ? std::string() : lapilli::text::js_trim(text.substr(0, colon));
		if (kid.empty()) throw core::ConfigError("CERNERE_OIDC_PREVIOUS_PUBLIC_KEYS entries must be \"kid:base64\"");
		for (const auto& [known, key] : keys.previous) {
			if (known == kid) throw core::ConfigError("duplicate kid \"" + kid + "\" in CERNERE_OIDC_PREVIOUS_PUBLIC_KEYS");
		}
		try {
			keys.previous.emplace_back(kid, core::rsa::Key::public_from_pem(key_pem(text.substr(colon + 1))));
		} catch (const core::rsa::RsaError& err) {
			throw core::ConfigError("CERNERE_OIDC_PREVIOUS_PUBLIC_KEYS kid=" + kid + ": " + err.what());
		}
	}
	return keys;
}

Config::OAuthClient load_oauth_client(const core::EnvSource& env, const std::string& prefix, const Config::OAuthClient& defaults) {
	const auto read = [&](const char* suffix, const std::string& fallback) {
		return core::env_string(env, prefix + suffix, fallback);
	};
	return {read("_CLIENT_ID", std::string()), read("_CLIENT_SECRET", std::string()), read("_REDIRECT_URI", defaults.redirect_uri)};
}

// dcrAllowedHosts (mcp-oauth/registration.ts)。
std::set<std::string> load_dcr_hosts(const core::EnvSource& env, const Config& c) {
	std::set<std::string> hosts;
	if (const auto raw = env("CERNERE_MCP_DCR_ALLOWED_HOSTS")) {
		for (const auto& entry : lapilli::text::split(*raw, ',')) {
			const auto host = lapilli::text::ascii_lower(lapilli::text::js_trim(entry));
			if (!host.empty()) hosts.insert(host);
		}
		return hosts;
	}
	hosts = Config{}.mcp_dcr_hosts;
	for (const auto& raw : {c.frontend_url, c.public_url}) {
		if (const auto url = lapilli::url::parse(raw)) hosts.insert(url->hostname);
	}
	return hosts;
}

} // namespace

std::optional<int> read_redis_db(const core::EnvSource& env) {
	const auto raw = env("REDIS_DB");
	if (!raw) return std::nullopt;
	const std::string value = lapilli::text::js_trim(*raw);
	if (value.empty()) return std::nullopt;
	const auto db = core::parse_integer<int>(value);
	if (value.size() > 2 || !db || *db < 0 || *db > 15) throw core::ConfigError("REDIS_DB must be an integer between 0 and 15");
	return db;
}

bool read_is_development(const core::EnvSource& env) {
	const std::string e = app_env(env);
	return e.empty() || e == "development" || e == "dev";
}

static void read_connect_origins(Config& c, const core::EnvSource& env) {
	c.listen_port = static_cast<int>(core::env_int(env, "LISTEN_PORT", 8080, 1, 65535));
	c.frontend_url = core::env_string(env, "FRONTEND_URL", std::string("http://localhost:5173"));
}

static void load_connect_settings(Config& c, const core::EnvSource& env) {
	c.public_url = without_trailing_slash(
	    core::env_string(env, "CERNERE_PUBLIC_URL", "http://localhost:" + std::to_string(c.listen_port)));
	c.connect_domain = core::env_string(env, "CERNERE_CONNECT_DOMAIN", connect::default_domain(c.frontend_url));
	if (!c.connect_domain.empty() && (!connect::is_domain(c.connect_domain) || !c.frontend_url.starts_with("https://"))) {
		throw core::ConfigError("CERNERE_CONNECT_DOMAIN must be a lowercase domain name, and FRONTEND_URL must be https");
	}
	c.oidc_issuer = without_trailing_slash(core::env_string(env, "CERNERE_OIDC_ISSUER", c.public_url));
	if (const auto pin = env("CERNERE_CONNECT_CONCORDIA_PIN")) {
		lapilli::json::Json fields;
		try {
			fields = lapilli::json::parse_strict(*pin, {{1024, 32, 3}});
		} catch (const lapilli::json::JsonError&) {
			throw core::ConfigError("Invalid CERNERE_CONNECT_CONCORDIA_PIN");
		}
		const auto read = [&](const char* key) {
			if (!fields.is_object()) return std::string{};
			const auto value = fields.find(key);
			return value != fields.end() && value->is_string() ? value->get<std::string>() : std::string{};
		};
		const auto issuer = read("issuer"), host = read("host"), user = read("userId");
		const auto kind = read("tenantKind"), tenant = read("tenantId");
		const auto origin = lapilli::url::parse(issuer);
		const auto canonical_uuid = [](const std::string& v) {
			return is_input_uuid(v) && v != "00000000-0000-0000-0000-000000000000" &&
			       v != "ffffffff-ffff-ffff-ffff-ffffffffffff" && v == lapilli::text::ascii_lower(v);
		};
		const bool tenant_valid = (kind == "personal" && tenant == user) || (kind == "organization" && canonical_uuid(tenant));
		if (fields.size() != 5 || !canonical_uuid(user) || !tenant_valid ||
		    !origin || origin->protocol != "https:" || origin->origin() != issuer || issuer != c.oidc_issuer ||
		    !connect::is_connectable(c, host))
			throw core::ConfigError("Invalid CERNERE_CONNECT_CONCORDIA_PIN");
		c.connect_owner = Config::ConnectOwner{issuer, user, kind == "personal" ? "personal" : tenant, host};
	}
}

Config load_project_registration_config(const core::EnvSource& env) {
	Config c;
	c.is_development = read_is_development(env);
	if (env("CERNERE_CONNECT_CONCORDIA_PIN")) {
		read_connect_origins(c, env);
		load_connect_settings(c, env);
	}
	return c;
}

Config load_config(const core::EnvSource& env) {
	Config c;
	const std::string e = app_env(env);
	c.is_production = e == "production" || e == "prod";
	c.is_development = read_is_development(env);
	c.device_sessions_enabled = core::env_bool(env, "CERNERE_DEVICE_SESSIONS_ENABLED");
	c.database_url = core::env_string(env, "DATABASE_URL", std::string("postgres://cernere:cernere@localhost:5432/cernere"));
	c.redis_url = core::env_string(env, "REDIS_URL", std::string("redis://127.0.0.1:6379"));
	c.redis_db = read_redis_db(env);
	read_connect_origins(c, env);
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
	// Excubitor が起動時に渡す版を先に使う (AIFormat RULE_SRE §2.3)。空の値は無いものとする。
	for (const char* name : {"EXCUBITOR_SERVICE_VERSION", "CERNERE_VERSION"}) {
		if (auto v = env(name); v && !v->empty()) {
			c.version = *v;
			break;
		}
	}
	try {
		c.paseto = core::paseto::load_keys(env);
	} catch (const std::runtime_error& err) {
		throw core::ConfigError(err.what());
	}
	const auto owner = env("CERNERE_EX_SETTINGS_OWNER_ID");
	const auto org = env("CERNERE_EX_SETTINGS_ORG_ID");
	const auto pin = env("CERNERE_EX_SETTINGS_PIN");
	if (owner || org || pin) {
		const auto parsed = pin && pin->size() <= 1024 ? lapilli::json::try_parse(*pin) : std::nullopt;
		const auto site = parsed && parsed->contains("site") && parsed->at("site").is_string()
		                    ? parsed->at("site").get<std::string>() : std::string{};
		if (!owner || !org || !is_input_uuid(*owner) || !is_input_uuid(*org) ||
		    site.empty() || site.size() > 96 || site.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != std::string::npos ||
		    !c.paseto || c.paseto->kid.empty() || c.paseto->kid.size() > 128 ||
		    !parsed || parsed->size() != 3 || !parsed->contains("kid") || parsed->at("kid") != c.paseto->kid ||
		    !parsed->contains("public_key") || parsed->at("public_key") != lapilli::crypto::base64_encode(c.paseto->public_key) ||
		    !frontend || frontend->origin() != c.frontend_url || !c.frontend_url.starts_with("https://") ||
		    std::ranges::find(c.webauthn_origins, c.frontend_url) == c.webauthn_origins.end())
			throw core::ConfigError("Invalid Concordia settings owner, organization, signing pin or WebAuthn origin");
		c.concordia_bind = Config::ConcordiaBind{*owner, *org, site};
	}
	c.secret_key = core::secret_box::load_key(env);

	load_connect_settings(c, env);
	c.oidc_keys = load_oidc_keys(env);
	c.mcp_dcr_hosts = load_dcr_hosts(env, c);
	c.github = load_oauth_client(env, "GITHUB", c.github);
	c.google = load_oauth_client(env, "GOOGLE", c.google);
	c.discord = load_oauth_client(env, "DISCORD", c.discord);
	c.glab = read_glab_config(env);
	c.workload_tls = read_workload_tls(env, c.listen_port);
	c.service_link = read_service_link(env, c.listen_port, c.workload_tls);
	if (c.service_link && !c.paseto) throw core::ConfigError("CERNERE_SERVICE_LINK_KEY requires the CERNERE_PASETO_* keys (they sign the credentials between services)");
	c.discord_alert_bot_token = core::env_string(env, "CERNERE_DISCORD_ALERT_BOT_TOKEN", std::string());
	c.google_hosted_domains = core::env_string(env, "GOOGLE_OIDC_HOSTED_DOMAINS", std::string());
	return c;
}

namespace {

/** 空でない値を port として読む。 */
int read_port(const std::string& raw, const std::string& name) {
	const int port = raw.size() <= 5 && raw.find_first_not_of("0123456789") == std::string::npos ? core::require_integer<int>(raw) : 0;
	if (port < 1 || port > 65535) throw core::ConfigError(name + " must be an integer port between 1 and 65535");
	return port;
}

/** Vault や環境変数で、改行を \n の 2 文字で渡した PEM を戻す。 */
std::string read_pem(const core::EnvSource& env, const char* key) {
	std::string pem = env(key).value_or("");
	for (std::size_t at = 0; (at = pem.find("\\n", at)) != std::string::npos; ++at) pem.replace(at, 2, "\n");
	return lapilli::text::js_trim(pem);
}

} // namespace

std::optional<WorkloadTls> read_workload_tls(const core::EnvSource& env, int listen_port) {
	std::vector<std::string> values, missing;
	for (const char* key : {"CERNERE_TLS_CERT_FILE", "CERNERE_TLS_KEY_FILE", "CERNERE_WORKLOAD_TLS_PORT"}) {
		values.push_back(lapilli::text::js_trim(env(key).value_or("")));
		if (values.back().empty()) missing.emplace_back(key);
	}
	if (missing.size() == values.size()) return std::nullopt;
	if (!missing.empty()) {
		throw core::ConfigError("Workload TLS listener requires CERNERE_TLS_CERT_FILE, CERNERE_TLS_KEY_FILE, CERNERE_WORKLOAD_TLS_PORT together (missing: " +
		                        lapilli::text::js_join(missing, ", ") + ")");
	}
	const int port = read_port(values[2], "CERNERE_WORKLOAD_TLS_PORT");
	if (port == listen_port) throw core::ConfigError("CERNERE_WORKLOAD_TLS_PORT must differ from LISTEN_PORT (the general listener stays plain HTTP)");
	return WorkloadTls{values[0], values[1], port};
}

std::optional<ServiceLinkConfig> read_service_link(const core::EnvSource& env, int listen_port, const std::optional<WorkloadTls>& workload) {
	ServiceLinkConfig out{.private_key_pem = read_pem(env, "CERNERE_SERVICE_LINK_KEY"), .port = {}};
	const auto port = lapilli::text::js_trim(env("CERNERE_SERVICE_LINK_PORT").value_or(""));
	out.host = lapilli::text::js_trim(env("CERNERE_SERVICE_LINK_HOST").value_or(""));
	if (!out.host.empty() && port.empty()) throw core::ConfigError("CERNERE_SERVICE_LINK_HOST requires CERNERE_SERVICE_LINK_PORT");
	if (out.private_key_pem.empty()) {
		if (!port.empty()) throw core::ConfigError("CERNERE_SERVICE_LINK_PORT requires CERNERE_SERVICE_LINK_KEY");
		return std::nullopt;
	}
	if (!out.host.empty() && !core::is_internal_ip(out.host)) {
		throw core::ConfigError("CERNERE_SERVICE_LINK_HOST must be one loopback, private or tailnet IP address");
	}
	if (port.empty()) return out;
	out.port = read_port(port, "CERNERE_SERVICE_LINK_PORT");
	if (*out.port == listen_port || (workload && *out.port == workload->port)) throw core::ConfigError("CERNERE_SERVICE_LINK_PORT must differ from the other listeners");
	return out;
}

std::optional<GlabConfig> read_glab_config(const core::EnvSource& env) {
	const auto value = [&env](const char* key, const char* fallback = "") { return lapilli::text::js_trim(env(key).value_or(fallback)); };
	static const std::regex uuid("[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}", std::regex::icase);
	static const std::regex slug("[A-Za-z0-9][A-Za-z0-9._-]{0,99}");
	GlabConfig out{.organization_id = value("CERNERE_GLAB_ORGANIZATION_ID"), .github = {}};
	if (!std::regex_match(out.organization_id, uuid)) return std::nullopt;
	GlabConfig::Github g{value("CERNERE_GLAB_GITHUB_ORG"), value("CERNERE_GLAB_GITHUB_APP_ID"), value("CERNERE_GLAB_GITHUB_INSTALLATION_ID"), read_pem(env, "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY"),
	                     value("CERNERE_GLAB_GITHUB_WEBHOOK_SECRET"), value("CERNERE_GLAB_GITHUB_STUDENT_TEAM", "students"), value("CERNERE_GLAB_GITHUB_ALUMNI_TEAM", "alumni")};
	const auto digits = [](const std::string& s) { return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos; };
	const auto named = [](const std::string& s) { return std::regex_match(s, slug); };
	if (named(g.org) && digits(g.app_id) && digits(g.installation_id) && g.private_key_pem.contains("PRIVATE KEY") &&
	    lapilli::text::js_length(g.webhook_secret) >= 16 && named(g.student_team) && named(g.alumni_team) && g.student_team != g.alumni_team) {
		out.github = std::move(g);
	}
	return out;
}

} // namespace cr::app

// Domain: platform-ops
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 6. 切り替え方 (並行稼働) / 6.1 切り替える前に要ること
#include "app/preflight.hpp"

#include "app/install_keys.hpp"
#include "app/oidc_keys.hpp"
#include "io/migrate.hpp"

namespace cr::app {

namespace {

std::string joined(const std::vector<std::string>& items) {
	std::string out;
	for (const auto& item : items) out += (out.empty() ? "" : ", ") + item;
	return out;
}

/** DB に保存した署名鍵を今の CERNERE_SECRET_KEY で読めるか。無いときに作らないよう、先に有無を見る。 */
bool stored_signing_key(io::Database& db, const Config& config, const PreflightLog& log, bool strict) {
	if (!db.query("SELECT to_regclass('public.oidc_signing_keys')::text AS name").at(0, "name") ||
	    db.query("SELECT 1 FROM oidc_signing_keys WHERE is_current").empty()) {
		if (strict) {
			log("error oidc: original signing key missing");
			return false;
		}
		log(config.secret_key ? "warn  oidc: no signing key yet (created on the first start)" : "warn  oidc: disabled (no signing key and no CERNERE_SECRET_KEY)");
		return true;
	}
	bool readable = false;
	db.transaction([&](io::Database& tx) {
		tx.query("SET TRANSACTION READ ONLY");
		try {
			readable = OidcKeys::load(tx, config, true).enabled();
		} catch (const core::ConfigError&) {
			readable = false;
		}
	});
	log(readable ? "ok    oidc: stored signing key is readable" : "error oidc: stored signing key is not readable with CERNERE_SECRET_KEY");
	return readable;
}

} // namespace

bool preflight(const Config& config, const core::EnvSource& env, io::Database& db, const std::function<bool()>& redis_ping,
               const std::filesystem::path& migrations, const PreflightLog& log, const std::function<std::string()>& try_service_link) {
	bool ok = true;
	const auto step = [&](const std::string& name, const std::function<bool()>& run) {
		try {
			ok = run() && ok;
		} catch (const std::exception& e) {
			log("error " + name + ": " + e.what());
			ok = false;
		}
	};
	log(std::string("ok    settings: ") + (config.is_production ? "production" : "development") + ", port " + std::to_string(config.listen_port) + " on " +
	    (config.listen_hosts.empty() ? "all interfaces" : joined(config.listen_hosts)));
	step("database", [&] {
		db.query("SELECT 1");
		log("ok    database: reachable");
		const auto pending = io::pending_migrations(db, migrations, io::skipped_migrations_from(migrations, core::env_string(env, "CERNERE_MIGRATIONS_SKIP", "")));
		log(pending.empty() ? "ok    migrations: none pending" : "warn  migrations: " + std::to_string(pending.size()) + " pending (" + joined(pending) + ")");
		return true;
	});
	step("redis", [&] {
		const bool reachable = redis_ping();
		log(reachable ? "ok    redis: reachable" : "error redis: not reachable");
		return reachable;
	});
	if (!config.oidc_keys.enabled) {
		log("warn  oidc: disabled (CERNERE_OIDC_MODE=off)");
	} else if (config.oidc_keys.signing) {
		log("ok    oidc: signing key from CERNERE_OIDC_PRIVATE_KEY");
	} else {
		step("oidc", [&] { return stored_signing_key(db, config, log, key_mode(env) != KeyMode::legacy); });
	}
	const auto feature = [&](const std::string& name, bool usable, const std::string& missing) {
		log(usable ? "ok    " + name + ": configured" : "warn  " + name + ": off (" + missing + ")");
	};
	feature("paseto", config.paseto.has_value(), "CERNERE_PASETO_*");
	feature("secret storage", config.secret_key.has_value(), "CERNERE_SECRET_KEY");
	feature("device sessions", config.device_keys.has_value(), "CERNERE_AUTH_SESSION_KEY");
	feature("recovery codes", config.recovery_key.has_value(), "CERNERE_RECOVERY_CODE_KEY");
	feature("github", config.github.configured(), "GITHUB_CLIENT_ID / _SECRET");
	feature("google", config.google.configured(), "GOOGLE_CLIENT_ID / _SECRET");
	feature("discord", config.discord.configured(), "DISCORD_CLIENT_ID / _SECRET");
	feature("discord alerts", !config.discord_alert_bot_token.empty(), "CERNERE_DISCORD_ALERT_BOT_TOKEN");
	feature("glab", config.glab.has_value(), "CERNERE_GLAB_ORGANIZATION_ID");
	feature("workload tls", config.workload_tls.has_value(), "CERNERE_TLS_* / CERNERE_WORKLOAD_TLS_PORT");
	log(config.screens ? "ok    screens: opens on " + config.screens->host + ":" + std::to_string(config.screens->port) : "warn  screens: off (CERNERE_SCREEN_PORT)");
	if (config.service_link) {
		step("service link", [&] {
			log("ok    service link: opens on " + try_service_link());
			return true;
		});
	} else {
		feature("service link", false, "CERNERE_SERVICE_LINK_KEY");
	}
	log(ok ? "check passed" : "check failed");
	return ok;
}

} // namespace cr::app

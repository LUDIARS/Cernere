// Domain: platform-ops
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 2. 内部の仕組みの棚卸し / 2.1 起動順 (index.ts / bootstrap.ts)
// cernere-server: C++ 版の常駐サーバ (段階 1 の範囲は PORTING.md §5)。
// 起動順は index.ts に合わせる: 設定 (足りなければ拒否) → Postgres / Redis の疎通 → 待受。
// migration は起動時には流さない (cernere-migrate を先に。Node 版との並行稼働中に二重に適用しないため)。
// `cernere-server --check` は、同じ設定で起動できるかを点検して終わる (DB にも Redis にも書かず、要求を受けない)。

#include <chrono>
#include <iostream>
#include <optional>
#include <string_view>
#include <utility>

#include "app/alert_start.hpp"
#include "app/background.hpp"
#include "app/chain_service.hpp"
#include "app/config.hpp"
#include "app/dispatch.hpp"
#include "app/external.hpp"
#include "app/glab.hpp"
#include "app/glab_chain.hpp"
#include "app/identity.hpp"
#include "app/logging.hpp"
#include "app/notify.hpp"
#include "app/oidc_clients.hpp"
#include "app/oidc_keys.hpp"
#include "app/onsite.hpp"
#include "app/passkey.hpp"
#include "app/preflight.hpp"
#include "app/service_keys.hpp"
#include "app/session_registry.hpp"
#include "app/session_store.hpp"
#include "app/vob.hpp"
#include "app/workload.hpp"
#include "app/browser.hpp"
#include "app/ws_server.hpp"
#include "core/log.hpp"
#include "core/time.hpp"
#include "app/install_keys.hpp"
#include "io/migrate.hpp"
#include "io/pg.hpp"
#include "io/redis.hpp"
#include "wire/service_link.hpp"
#include "wire/delegation.hpp"

namespace {

using namespace cr;

int check() {
	const auto say = [](const std::string& line) { std::cout << line << std::endl; };
	try {
		const auto env = core::process_env();
		const app::Config config = app::startup_config(env);
		const auto site = app::front::load_browser(env, config, app::screens::embedded_files());
		say(site ? "ok    browser: opens on 127.0.0.1:" + std::to_string(site->port) : "warn  browser: off (CERNERE_WEB_PORT)");
		io::PgPoolOptions options;
		options.max_connections = 1;
		io::PgPool db(config.database_url, options);
		if (app::key_mode(env) != app::KeyMode::legacy) app::check_key_references(config, db);
		io::Redis redis(io::parse_redis_url(config.redis_url, config.redis_db));
		if (env("CERNERE_DELEGATION_POLICY")) {
			app::SessionStore sessions(redis, db, config);
			(void)wire::delegation::configured(env, db, sessions, config);
		}
		if (config.workload_tls) {
			app::SessionStore sessions(redis, db, config);
			const app::workload::WorkloadListener certificate(db, sessions, config); // 証明書と鍵を読むだけ
		}
		return app::preflight(config, env, db, [&redis] { return redis.ping(); }, io::resolve_migrations_dir(std::filesystem::current_path()), say,
		                      [&config] { return wire::try_service_link(config); })
		           ? 0
		           : 1;
	} catch (const std::exception& e) {
		say(std::string("error settings: ") + e.what());
		say("check failed");
		return 1;
	}
}

} // namespace

int main(int argc, char** argv) {
	if (argc == 2 && std::string_view(argv[1]) == "--check") return check();
	if (argc != 1) {
		std::cerr << "usage: cernere-server [--check]\n";
		return 64;
	}
	std::optional<app::FileLogs> logs; // 起動の失敗の行もファイルに残す
	try {
		const auto env = core::process_env();
		logs.emplace(env);
		const app::Config config = app::startup_config(env);
		if (!config.paseto) {
			core::log::warn("[paseto] CERNERE_PASETO_SECRET_KEY/_PUBLIC_KEY not set — falling back to HS256 only");
		} else {
			std::string previous;
			for (const auto& k : config.paseto->verify_keys) {
				if (!k.current) previous += (previous.empty() ? "" : ",") + k.kid;
			}
			core::log::info("[paseto] enabled (signing kid=" + config.paseto->kid + (previous.empty() ? "" : ", previous=" + previous) + ")");
		}
		io::PgPool db(config.database_url);
		if (!db.ping()) {
			core::log::error("[cernere] database is not reachable");
			return 1;
		}
		if (app::key_mode(env) != app::KeyMode::legacy) app::check_key_references(config, db);
		io::Redis redis(io::parse_redis_url(config.redis_url, config.redis_db));
		if (!redis.ping()) {
			core::log::error("[cernere] redis is not reachable");
			return 1;
		}
		core::log::info("[redis] Connected");
		app::SessionStore sessions(redis, db, config);
		auto delegation = wire::delegation::configured(env, db, sessions, config);
		const app::OidcKeys oidc_keys = app::OidcKeys::load(db, config, app::key_mode(env) != app::KeyMode::legacy);
		app::identity::purge(db);
		app::SessionRegistry registry;
		app::Dispatcher dispatcher(db, sessions, config);
		app::ProjectRegistry projects;
		dispatcher.set_project_registry(&projects);
		dispatcher.set_presence(&registry);
		app::register_commands(dispatcher);
		app::oidc::register_client_commands(dispatcher, oidc_keys);
		app::External external(app::make_outbound());
		const app::notify::Notifier notifier{db, config, &registry, external.fetch};
		app::notify::register_alert_start(dispatcher, notifier);
		app::vob::register_commands(dispatcher, external);
		app::glab::Runtime glab(config, external.fetch);
		app::glab::register_commands(dispatcher, glab);
		app::workload::register_commands(dispatcher);
		app::service_keys::register_commands(dispatcher);
		app::ProjectDispatcher project_dispatcher;
		app::register_project_ws_commands(project_dispatcher);
		if (delegation) {
			delegation->register_owner_commands(dispatcher);
			delegation->register_project_commands(project_dispatcher);
		}

		app::chain::Service chains(db, config, dispatcher);
		registry.on_user_closed([&chains](const std::string& user_id) { chains.desk().revoke(user_id); });
		app::glab::register_chains(chains, glab);
		app::notify::register_alert_chain(chains, notifier);
		app::vob::register_chains(chains, external);
		app::register_signup_chain(chains, app::AuthDeps{db, sessions, config, &projects, &registry, &external});
		chains.start();

		app::WsServer server({config, db, redis, sessions, dispatcher, registry, projects, project_dispatcher, &oidc_keys, &external, &glab, &chains});
		const auto port = static_cast<unsigned short>(config.listen_port);
		if (config.listen_hosts.empty()) {
			server.listen("0.0.0.0", port);
			try {
				server.listen("::", port);
			} catch (const std::exception&) {
				// IPv6 が無い環境では IPv4 だけで待ち受ける。
			}
			core::log::info("[cernere] listening on http://localhost:" + std::to_string(port));
		} else {
			for (const auto& host : config.listen_hosts) {
				server.listen(host, port);
				core::log::info("[cernere] listening on http://" + (host.find(':') != std::string::npos ? "[" + host + "]" : host) + ":" + std::to_string(port));
			}
		}
		if (const auto site = app::front::load_browser(env, config, app::screens::embedded_files())) {
			server.listen_browser("127.0.0.1", site->port, site);
			core::log::info("[cernere] browser on http://127.0.0.1:" + std::to_string(site->port));
		}
		server.start();
		// workload の token の発行と確認だけを、別のポートの TLS で受ける。
		std::optional<app::workload::WorkloadListener> workload;
		if (config.workload_tls) {
			workload.emplace(db, sessions, config);
			const auto tls_port = static_cast<unsigned short>(config.workload_tls->port);
			if (config.listen_hosts.empty()) {
				workload->listen("0.0.0.0", tls_port);
				try {
					workload->listen("::", tls_port);
				} catch (const std::exception&) {
					// IPv6 が無い環境では IPv4 だけで待ち受ける。
				}
			}
			for (const auto& host : config.listen_hosts) workload->listen(host, tls_port);
			workload->start();
			core::log::info("[cernere] workload TLS on port " + std::to_string(tls_port));
		}
		// サービス間の接続。登録した鍵を示したサービスだけがつながる。
		std::optional<wire::ServiceLink> link;
		if (config.service_link) {
			link.emplace(app::AuthDeps{db, sessions, config, &projects, &registry, &external}, project_dispatcher, wire::LinkLimits{}, std::string{}, delegation.get());
			core::log::info("[cernere] service link open (key " + link->key_sha256() +
			                (config.service_link->port ? ", port " + std::to_string(link->remote_port()) : ", this machine only") + ")");
		}
		using namespace std::chrono_literals;
		const app::Periodic venue_sweeper("venue.sweep", 1h, [&db] { app::purge_venue_challenges(db); });
		const app::Periodic vob_sweeper("vob.sweep", 1h, [&db] { app::vob::sweep_tokens(db); });
		const app::Periodic outbox("notify.outbox", 5s, [&notifier] { app::notify::drain_outbox(notifier); });
		const app::Periodic digest("notify.access_digest", 15min, [&db, since = core::now_ms()]() mutable {
			// 失敗した回の分は次の回で数え直さない (Node 版と同じ)。
			app::notify::send_access_request_digest(db, std::exchange(since, core::now_ms()));
		});
		server.run_until_signal();
		return 0;
	} catch (const std::exception& e) {
		core::log::error(std::string("[cernere] fatal: ") + e.what());
		return 1;
	}
}

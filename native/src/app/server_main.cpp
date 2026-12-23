#include "app/onsite.hpp"
#include <condition_variable>
#include <thread>
#include "app/identity.hpp"
// cernere-server: C++ 版の常駐サーバ (段階 1 の範囲は PORTING.md §5)。
// 起動順は index.ts に合わせる: 設定 (足りなければ拒否) → Postgres / Redis の疎通 → 待受。
// migration は起動時には流さない (cernere-migrate を先に。Node 版との並行稼働中に二重に適用しないため)。

#include <iostream>

#include "app/config.hpp"
#include "app/ses.hpp"
#include "app/dispatch.hpp"
#include "app/external.hpp"
#include "app/oidc_clients.hpp"
#include "app/oidc_keys.hpp"
#include "app/session_registry.hpp"
#include "app/session_store.hpp"
#include "app/ws_server.hpp"
#include "io/pg.hpp"
#include "io/redis.hpp"

int main() {
	using namespace cr;
	try {
		const app::Config config = app::load_config(core::process_env());
		const auto mail = app::make_ses_sender(config);
		if (!config.paseto) {
			std::cerr << "[paseto] CERNERE_PASETO_SECRET_KEY/_PUBLIC_KEY not set — falling back to HS256 only\n";
		} else {
			std::string previous;
			for (const auto& k : config.paseto->verify_keys) {
				if (!k.current) previous += (previous.empty() ? "" : ",") + k.kid;
			}
			std::cout << "[paseto] enabled (signing kid=" << config.paseto->kid << (previous.empty() ? "" : ", previous=" + previous)
			          << ")" << std::endl;
		}
		io::PgPool db(config.database_url);
		if (!db.ping()) {
			std::cerr << "[cernere] database is not reachable\n";
			return 1;
		}
		app::identity::purge(db);
		io::Redis redis(io::parse_redis_url(config.redis_url, config.redis_db));
		if (!redis.ping()) {
			std::cerr << "[cernere] redis is not reachable\n";
			return 1;
		}
		std::cout << "[redis] Connected" << std::endl;
		const app::OidcKeys oidc_keys = app::OidcKeys::load(db, config);
		app::SessionStore sessions(redis, db, config);
		app::SessionRegistry registry;
		app::Dispatcher dispatcher(db, sessions, config);
		app::ProjectRegistry projects;
		dispatcher.set_project_registry(&projects);
		dispatcher.set_presence(&registry);
		app::register_commands(dispatcher);
		app::oidc::register_client_commands(dispatcher, oidc_keys);
		app::register_alert_mail(dispatcher, mail);
		app::External external(app::make_outbound());
		app::ProjectDispatcher project_dispatcher;
		app::register_project_ws_commands(project_dispatcher);

		app::WsServer server({config, db, redis, sessions, dispatcher, registry, projects, project_dispatcher, mail, &oidc_keys, &external});
		const auto port = static_cast<unsigned short>(config.listen_port);
		if (config.listen_hosts.empty()) {
			server.listen("0.0.0.0", port);
			try {
				server.listen("::", port);
			} catch (const std::exception&) {
				// IPv6 が無い環境では IPv4 だけで待ち受ける。
			}
			std::cout << "[cernere] listening on http://localhost:" << port << std::endl;
		} else {
			for (const auto& host : config.listen_hosts) {
				server.listen(host, port);
				std::cout << "[cernere] listening on http://" << (host.find(':') != std::string::npos ? "[" + host + "]" : host)
				          << ":" << port << std::endl;
			}
		}
		server.start();
		std::jthread venue_sweeper([&db](std::stop_token stop) {
			std::mutex mutex;
			std::condition_variable_any wait;
			std::unique_lock lock(mutex);
			while (!stop.stop_requested()) {
				wait.wait_for(lock, stop, std::chrono::hours(1), [] { return false; });
				if (stop.stop_requested()) break;
				try {
					app::purge_venue_challenges(db);
				} catch (const std::exception&) {
					std::cerr << "[venue] challenge sweep failed\n";
				}
			}
		});
		server.run_until_signal();
		return 0;
	} catch (const std::exception& e) {
		std::cerr << "[cernere] fatal: " << e.what() << "\n";
		return 1;
	}
}

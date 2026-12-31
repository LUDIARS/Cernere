// Domain: web-frontend
#include "app/browser.hpp"
#include "lapilli/url.hpp"

namespace cr::app::front {

std::shared_ptr<const Browser> load_browser(const core::EnvSource& env, const Config& config, std::span<const screens::File> files) {
	const auto receiver = env("CERNERE_OWNER_RECEIVER");
	if (!env("CERNERE_WEB_PORT")) {
		if (receiver) throw core::ConfigError("CERNERE_OWNER_RECEIVER requires CERNERE_WEB_PORT");
		return {};
	}
	const auto port = static_cast<unsigned short>(core::env_int(env, "CERNERE_WEB_PORT", 0, 1, 65535));
	if (!port || port == config.listen_port || (config.workload_tls && port == config.workload_tls->port) || (config.service_link && config.service_link->port == port))
		throw core::ConfigError("CERNERE_WEB_PORT must be a port of its own");
	if (receiver) {
		const auto u = lapilli::url::parse(*receiver);
		if (!config.concordia_bind || !u || u->protocol != "https:" || u->hostname != "127.0.0.1" || u->port.empty() || u->port == "0" || u->origin() != *receiver ||
		    *receiver == config.frontend_url)
			throw core::ConfigError("CERNERE_OWNER_RECEIVER must be an https origin on 127.0.0.1 with a port, and needs the Concordia binding");
	}
	return std::make_shared<Browser>(port, screens::Site(files), receiver.value_or(""));
}

} // namespace cr::app::front

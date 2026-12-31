// Domain: web-frontend
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "app/browser.hpp"
#include "lapilli/url.hpp"

namespace cr::app::front {

namespace fs = std::filesystem;

namespace {

constexpr std::uintmax_t max_file_bytes = 8 * 1024 * 1024, max_total_bytes = 32 * 1024 * 1024;

const std::map<std::string, std::string, std::less<>>& served_types() {
	static const std::map<std::string, std::string, std::less<>> types{
	    {".js", "text/javascript; charset=utf-8"}, {".css", "text/css; charset=utf-8"}, {".html", "text/html; charset=utf-8"}, {".svg", "image/svg+xml"},
	    {".ico", "image/x-icon"}, {".png", "image/png"}, {".woff2", "font/woff2"}};
	return types;
}

/** root の下のファイルを、起動時に全部読む。要求からファイルの場所を組み立てないので、外のファイルには届かない。 */
void read_files(Browser& site, const fs::path& root) {
	std::uintmax_t total = 0;
	for (const auto& entry : fs::recursive_directory_iterator(root)) {
		if (entry.is_symlink() || !entry.is_regular_file()) continue;
		const auto rel = entry.path().lexically_relative(root);
		const auto path = "/" + rel.generic_string();
		if (path.contains("/.") || path.find_first_not_of("/ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._") != std::string::npos) continue;
		const auto type = served_types().find(rel.extension().string());
		if (type == served_types().end()) continue;
		if (entry.file_size() > max_file_bytes || (total += entry.file_size()) > max_total_bytes) throw core::ConfigError("web assets too large: " + path);
		std::ifstream in(entry.path(), std::ios::binary);
		if (!in) throw core::ConfigError("unreadable web asset: " + path);
		std::string bytes(std::istreambuf_iterator<char>(in), {});
		if (in.bad() || bytes.size() != entry.file_size()) throw core::ConfigError("incomplete web asset: " + path);
		site.files.emplace(path, Browser::Asset{type->second, std::move(bytes)});
	}
}

} // namespace

std::shared_ptr<const Browser> load_browser(const core::EnvSource& env, const Config& config) {
	const auto receiver = env("CERNERE_OWNER_RECEIVER");
	if (!env("CERNERE_WEB_PORT")) {
		if (receiver || env("CERNERE_WEB_ROOT")) throw core::ConfigError("CERNERE_WEB_ROOT and CERNERE_OWNER_RECEIVER require CERNERE_WEB_PORT");
		return {};
	}
	auto site = std::make_shared<Browser>();
	site->port = static_cast<unsigned short>(core::env_int(env, "CERNERE_WEB_PORT", 0, 1, 65535));
	if (!site->port || site->port == config.listen_port || (config.workload_tls && site->port == config.workload_tls->port) ||
	    (config.service_link && config.service_link->port == site->port))
		throw core::ConfigError("CERNERE_WEB_PORT must be a port of its own");
	std::string name;
	if (receiver) {
		const auto u = lapilli::url::parse(*receiver);
		if (!config.concordia_bind || !u || u->protocol != "https:" || u->hostname != "127.0.0.1" || u->port.empty() || u->port == "0" || u->origin() != *receiver ||
		    *receiver == config.frontend_url)
			throw core::ConfigError("CERNERE_OWNER_RECEIVER must be an https origin on 127.0.0.1 with a port, and needs the Concordia binding");
		name = config.concordia_bind->site;
	}
	const fs::path root = core::env_string(env, "CERNERE_WEB_ROOT", "web");
	if (root.empty() || fs::is_symlink(root) || !fs::is_directory(root)) throw core::ConfigError("CERNERE_WEB_ROOT is not a directory: " + root.string());
	read_files(*site, root);
	if (!site->files.contains("/index.html")) throw core::ConfigError("index.html is missing in " + root.string());
	site->files["/owner-config.js"] = {"text/javascript; charset=utf-8",
	                                   "export const site=" + Json(name).dump() + ",receiver=" + Json(receiver.value_or("")).dump() + ";"};
	return site;
}

} // namespace cr::app::front

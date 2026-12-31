// Domain: web-frontend
#include "app/browser.hpp"
#include "lapilli/url.hpp"
#include <filesystem>
#include <fstream>
#include <iterator>

namespace cr::app::front {
namespace fs=std::filesystem;

std::shared_ptr<const Browser> load_browser(const core::EnvSource& env,const Config& config) {
    const auto receiver=env("CERNERE_OWNER_RECEIVER");
    if (!env("CERNERE_WEB_PORT")) {
        if (receiver || env("CERNERE_WEB_ROOT")) throw core::ConfigError("browser port required");
        return {};
    }
    auto site=std::make_shared<Browser>();
    site->port=static_cast<unsigned short>(core::env_int(env,"CERNERE_WEB_PORT",0,1,65535));
    if (!site->port || site->port==config.listen_port || (config.workload_tls && site->port==config.workload_tls->port) ||
        (config.service_link && config.service_link->port==site->port)) throw core::ConfigError("invalid browser port");
    std::string name;
    if (receiver) {
        auto u=lapilli::url::parse(*receiver);
        if (!config.concordia_bind || !u || u->protocol!="https:" || u->hostname!="127.0.0.1" ||
            u->port.empty() || u->port=="0" || u->origin()!=*receiver || *receiver==config.frontend_url)
            throw core::ConfigError("invalid owner receiver");
        name=config.concordia_bind->site;
    }
    const fs::path root=core::env_string(env,"CERNERE_WEB_ROOT","web");
    if (root.empty() || fs::is_symlink(root) || !fs::is_directory(root)) throw core::ConfigError("missing web root");
    const std::map<std::string,std::string> types{
        {".js","text/javascript; charset=utf-8"},{".css","text/css; charset=utf-8"},{".html","text/html; charset=utf-8"},
        {".svg","image/svg+xml"},{".ico","image/x-icon"},{".png","image/png"},{".woff2","font/woff2"}};
    std::uintmax_t total=0;
    for (const auto& entry:fs::recursive_directory_iterator(root)) {
        if (entry.is_symlink() || !entry.is_regular_file()) continue;
        const auto rel=entry.path().lexically_relative(root);
        const auto path="/"+rel.generic_string();
        if (path.contains("/.") || path.find_first_not_of("/ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._")!=std::string::npos) continue;
        const auto type=types.find(rel.extension().string());
        if (type==types.end()) continue;
        if (entry.file_size()>8*1024*1024 || (total+=entry.file_size())>32*1024*1024)
            throw core::ConfigError("web assets too large");
        std::ifstream in(entry.path(),std::ios::binary);
        if (!in) throw core::ConfigError("unreadable web asset");
        std::string bytes(std::istreambuf_iterator<char>(in),{});
        if (in.bad() || bytes.size()!=entry.file_size()) throw core::ConfigError("incomplete web asset");
        site->files.emplace(path,Browser::Asset{type->second,std::move(bytes)});
    }
    if (!site->files.contains("/index.html") || !site->files.contains("/main.js"))
        throw core::ConfigError("incomplete browser application");
    site->files["/owner-config.js"]={"text/javascript; charset=utf-8",
        "export const site="+Json(name).dump()+",receiver="+Json(receiver.value_or("")).dump()+";"};
    return site;
}
}

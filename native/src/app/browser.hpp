// Domain: web-frontend
#pragma once
#include "app/http_routes.hpp"
#include "core/env.hpp"
#include <map>
#include <mutex>
#include <chrono>

namespace cr::app::front {
struct Browser {
    struct Asset { std::string type, data; };
    unsigned short port{};
    std::map<std::string, Asset, std::less<>> files;
    mutable std::mutex mutex;
    mutable std::string policy;
    mutable std::chrono::steady_clock::time_point expires{};
};
std::shared_ptr<const Browser> load_browser(const core::EnvSource&, const Config&);
bool browser_target(std::string_view target);
bool public_api(std::string_view path);
std::string embedding_policy(const Json& origins);
void browser_request(const std::shared_ptr<const Browser>&, const std::shared_ptr<WsServer::Impl>&,
                     Request&&, lapilli::http::Responder);
}

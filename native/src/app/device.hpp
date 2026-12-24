// Domain: authentication
// @implements SPEC-DEVICE-SESSION
// @implements SPEC-DEVICE-ROTATION
#pragma once

#include "app/auth_http.hpp"

namespace cr::app::browser_device {
TokenPair issue(io::Database &tx, const Config &config, const AuthRequestCtx &ctx, const std::string &user,
                const std::string &passkey, const Json &authentication, std::int64_t epoch,
                std::vector<std::string> &cookies);
HttpReply route(AuthDeps &d, const std::string &action, const std::string &header, const AuthRequestCtx &ctx);
Json list(io::Database &db, const std::string &user);
} // namespace cr::app::browser_device

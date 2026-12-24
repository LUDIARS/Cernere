// Domain: authentication
// @implements SPEC-DEVICE-PAIRING
#pragma once
#include "app/auth_http.hpp"
namespace cr::app::pairing {
Json options(AuthDeps &, const std::string &user, const std::string &label);
std::string device_label(const std::string &agent);
Json create(AuthDeps &, const std::string &user);
Json begin(AuthDeps &, const Json &, const AuthRequestCtx &);
Json finish(AuthDeps &, const Json &, const AuthRequestCtx &);
Json manage(AuthDeps &, const std::string &action, const std::string &user, const std::string &token, const Json &,
            const std::string &proof);
} // namespace cr::app::pairing

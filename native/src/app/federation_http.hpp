#pragma once
#include "app/auth_http.hpp"
namespace cr::app {
HttpReply federation_route(AuthDeps &, const std::string &, const std::string &, const std::string &,
                           const AuthRequestCtx &);
}

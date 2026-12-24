// Domain: authentication
// @implements SPEC-DEVICE-RECOVERY
#pragma once
#include "app/auth_http.hpp"
#include "app/dispatch.hpp"
namespace cr::app::recovery {
HttpReply self_service(AuthDeps &, const std::string &, const Json &, const AuthRequestCtx &, const std::string &);
Json registration_options(AuthDeps &, const std::string &, const std::string &);
Json confirmation_options(const Config &);
void register_commands(Dispatcher &);
Json handle(AuthDeps &, bool begin, const Json &, const AuthRequestCtx &);
} // namespace cr::app::recovery

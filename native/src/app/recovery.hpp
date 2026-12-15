#pragma once
#include "app/auth_http.hpp"
#include "app/dispatch.hpp"
namespace cr::app::recovery {
void register_commands(Dispatcher &);
Json handle(AuthDeps &, bool begin, const Json &, const AuthRequestCtx &);
} // namespace cr::app::recovery

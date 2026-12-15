#pragma once
#include "app/auth_http.hpp"
#include "app/dispatch.hpp"

namespace cr::app {
void register_consent(Dispatcher &);
// A blocked service login returns the consent_required body. Callers must not issue a code then.
std::optional<Json> service_consent_gate(AuthDeps &, const Json &auth_user, const Json &binding,
                                         const std::string &channel, const Json &continuation, bool deliver = true);
HttpReply consent_route(AuthDeps &, const std::string &action, const std::string &body, const std::string &header,
                        const AuthRequestCtx &);
} // namespace cr::app

// Domain: authentication
// @implements SPEC-COMPOSITE-OPERATION-GUARD
// @implements SPEC-COMPOSITE-DELEGATION
#pragma once
#include "app/auth_http.hpp"
namespace cr::app::service {
HttpReply composite_onsite(AuthDeps &, const std::string &, const std::string &, const std::string &, const AuthRequestCtx &);
std::optional<Json> onsite_step(AuthDeps &, bool, const std::string &, const std::string &, const std::string &,
                                const Json &, const std::string &);
HttpReply exchange(AuthDeps &, const Json &, const std::string &header);
HttpReply session_code(AuthDeps &, const Json &, const std::string &header);
HttpReply authority(AuthDeps &, const std::string &action, const std::string &body, const std::string &header);
} // namespace cr::app::service

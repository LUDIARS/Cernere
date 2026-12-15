#pragma once
#include "app/auth_http.hpp"
namespace cr::app {
std::optional<Json> onsite_requirement(const Json &);
std::optional<Json> project_onsite(AuthDeps &, const Json &, const std::string &, const std::string &,
                                   const std::string &, const std::string &, const std::string &);
void commit_onsite(io::Database &, io::Redis &, const Json &, const std::string &);
void purge_venue_challenges(io::Database &);
HttpReply venue_route(AuthDeps &, const std::string &, const std::string &, const std::string &, const AuthRequestCtx &);
HttpReply kiosk_route(AuthDeps &, const std::string &, const std::string &, const std::string &, const AuthRequestCtx &);
}

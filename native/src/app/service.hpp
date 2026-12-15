#pragma once
#include "app/auth_http.hpp"
namespace cr::app::service {
HttpReply exchange(AuthDeps &, const Json &, const std::string &header);
HttpReply session_code(AuthDeps &, const Json &, const std::string &header);
HttpReply authority(AuthDeps &, const std::string &action, const std::string &body, const std::string &header);
} // namespace cr::app::service

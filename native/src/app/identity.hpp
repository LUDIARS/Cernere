// Domain: authentication
// @spec 顔認証の同意記録と失効指示
#pragma once
#include "app/auth_http.hpp"
namespace cr::app::identity {
void purge(io::Database &);
HttpReply route(AuthDeps &, const std::string &action, const std::string &body, const std::string &header,
                const std::string &query);
void validate_payload(const std::string &op, const Json &payload);
Json scoped(io::Database &, const std::string &op, const std::string &user, const Json &payload);
} // namespace cr::app::identity

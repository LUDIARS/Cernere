#pragma once
#include "app/user_session.hpp"
#include <set>

namespace cr::app {
using PermissionKeys = std::set<std::string>;
PermissionKeys denied_permission_keys(io::Database &, const std::string &user, const std::string &service);
Json project_permissions(const Json &definition, const PermissionKeys &granted, const PermissionKeys &denied,
                         const PermissionKeys &optouts);
Json get_user_permissions(io::Database &, const std::string &project, const std::string &user);
} // namespace cr::app

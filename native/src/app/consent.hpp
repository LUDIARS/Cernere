#pragma once
#include "app/user_session.hpp"
#include <set>

namespace cr::app {
using PermissionKeys = std::set<std::string>;
Json require_service_operation_policy(const Json &definition, const std::string &action);
PermissionKeys denied_permission_keys(io::Database &, const std::string &user, const std::string &service);
Json project_permissions(const Json &definition, const PermissionKeys &granted, const PermissionKeys &denied,
                         const PermissionKeys &optouts);
Json get_user_permissions(io::Database &, const std::string &project, const std::string &user);
std::vector<std::string> consent_declaration_errors(const Json &definition, const Json &previous);
Json consent_requirement(const Json &definition, const Json &granted, const Json &denied, const Json &sharing);
std::string consent_gate_action(std::string_view mode, bool satisfied, bool mandatory, bool missing_fields);
} // namespace cr::app

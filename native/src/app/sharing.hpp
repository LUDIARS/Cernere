// Domain: project-data
#pragma once
#include "app/user_session.hpp"
namespace cr::app {
// Call only for active columns. An explicit empty columns list grants nothing.
bool share_permits(const Json &share, const Json &column, const std::string &name);
} // namespace cr::app

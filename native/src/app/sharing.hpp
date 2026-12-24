// Domain: project-data
// @spec プロジェクト管理設計 / YAML フォーマット / Managed Schemaのカラム共有
#pragma once
#include "app/user_session.hpp"
namespace cr::app {
// Call only for active columns. An explicit empty columns list grants nothing.
bool share_permits(const Json &share, const Json &column, const std::string &name);
} // namespace cr::app

#pragma once
#include "app/project_dispatch.hpp"
namespace cr::app {
std::string column_default(const std::string &value, const std::string &type);
Json update_schema(io::Database &, io::Redis &, const Config &, const std::string &key, Json payload,
                   const std::string &admin = {}, bool create = false);
} // namespace cr::app

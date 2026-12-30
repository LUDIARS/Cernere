// Domain: configuration-secrets
#pragma once

#include "app/config.hpp"
#include "io/pg.hpp"

namespace cr::app {

// No implicit provisioning. Only the migration step of a fresh local installation may write.
enum class KeyMode { legacy, vault, local };
KeyMode key_mode(const core::EnvSource& env);
Config startup_config(const core::EnvSource& env);
void check_key_references(const Config& config, io::Database& db);
void migrate_with_local_keys(const core::EnvSource& env, io::Database& coordinator, const std::function<void()>& migrate);

} // namespace cr::app

#pragma once
// /auth WS の本人向けモジュール (server/src/commands.ts の profile / user、
// notify/security-event-command.ts、auth/user-access-command.ts、auth/device-command.ts)。
//
// action proof (パスキーでの確認) を要るもの (user_access.decide・device_session.revoke / revoke_all・
// user.delete_account) は段階 3 (WebAuthn) まで 501 で断る。

#include "app/dispatch.hpp"
#include "core/env.hpp"

namespace cr::app {

/** project_definition / org_project (commands_project.cpp)。register_commands から呼ぶ。 */
void register_project_commands(Dispatcher& dispatcher);

/** hqTestAccountDeletionEnabled (auth/hq-test-account-deletion.ts, SPEC-HQ-TEST-ACCOUNT-DELETION)。 */
bool hq_test_account_deletion_enabled(const core::EnvSource& env);

/** accessReviewOrigin (auth/access-review-origin.ts): registrationOrigin・exception・defaultDecision。未知の値は会場外 (例外) 側。 */
Json access_review_origin(const std::optional<std::string>& origin);

/** ILIKE のワイルドカード (\ % _) を literal にし、前後に % を付ける。 */
std::string ilike_contains_pattern(const std::string& query);

} // namespace cr::app

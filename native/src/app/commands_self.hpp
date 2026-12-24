// Domain: authentication
// @implements SPEC-DEVICE-REVOCATION
// @implements SPEC-HQ-TEST-ACCOUNT-DELETION
// @spec 認証フロー一覧 / 利用許可 (許可制 案 A、2026-10-15)
#pragma once
// /auth WS の本人向けモジュール (server/src/commands.ts の profile / user、
// notify/security-event-command.ts、auth/user-access-command.ts、auth/device-command.ts)。

#include "app/dispatch.hpp"
#include "core/env.hpp"

namespace cr::app {

/** project_definition / org_project (commands_project.cpp)。register_commands から呼ぶ。 */
void register_project_commands(Dispatcher& dispatcher);

/** hqTestAccountDeletionEnabled (auth/hq-test-account-deletion.ts, SPEC-HQ-TEST-ACCOUNT-DELETION)。 */
bool hq_test_account_deletion_enabled(const core::EnvSource& env);

/** accessReviewOrigin (auth/access-review-origin.ts): registrationOrigin・exception・defaultDecision。未知の値は会場外 (例外) 側。 */
Json access_review_origin(const std::optional<std::string>& origin);

/**
 * deleteUserAccount: 顔認証の失効を残し、操作記録を消し、連携から外してから利用者を消す。
 * 居なければ 404、組織の所有者なら 409。誰が消してよいかは呼び出し側が確かめる。
 */
Json delete_user_account(io::Database& db, const std::string& target);

/** ILIKE のワイルドカード (\ % _) を literal にし、前後に % を付ける。 */
std::string ilike_contains_pattern(const std::string& query);

} // namespace cr::app

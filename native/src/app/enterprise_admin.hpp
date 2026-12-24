// Domain: enterprise-authentication
// @implements SPEC-ENTERPRISE-ADMIN
// @implements SPEC-ENTERPRISE-CONNECTION
#pragma once
// 企業接続の管理 (enterprise/admin-command.ts・connections.ts の書く側・identity-suggestions.ts)。
// /auth の enterprise モジュール。管理者だけで、変更には操作ごとの確認が要る (action_policy)。

#include "app/dispatch.hpp"

namespace cr::app::enterprise {

void register_admin_commands(Dispatcher& dispatcher);

} // namespace cr::app::enterprise

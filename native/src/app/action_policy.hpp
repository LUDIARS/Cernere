// Domain: authorization
// @spec 認証フロー一覧 / 共通: Action authentication (破壊的操作の step-up)
#pragma once
// /auth WS の破壊的な操作と、要求する action proof の対象 (auth/action-policy.ts の resolveWsActionTarget)。

#include <optional>
#include <string>

#include "lapilli/json.hpp"

namespace cr::app {

struct WsProofTarget {
	std::string action;   // 例 "organization.delete"
	std::string resource; // 対象の id。空にならない
};

/**
 * proof が要る操作なら対象を返す。要らない操作は nullopt。
 * 対象の id が payload に無ければ AppError(400)。未移植かどうかはここでは見ない (dispatch が先に断る)。
 */
std::optional<WsProofTarget> ws_proof_target(const std::string& user_id, const std::string& module, const std::string& action,
                                             const lapilli::json::Json& payload);

} // namespace cr::app

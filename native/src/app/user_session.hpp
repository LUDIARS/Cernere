// Domain: authentication
// @implements SPEC-DEVICE-REVOCATION
// @spec トークン用途・既定値・共通プロフィールの境界 / トークン用途の分離
#pragma once
// 利用者トークンの検証と、今の利用者の状態との照合 (auth/jwt.ts verifyToken + auth/user-session-state.ts)。
//
// 失効 (Revoked) と基盤障害 (io::DbError) を分ける: 前者は 401 でセッションを捨て、後者は 503 のまま伝える
// (一過性の DB 障害を恒久ログアウトに化けさせない)。

#include <optional>
#include <stdexcept>
#include <string>

#include "app/config.hpp"
#include "io/pg.hpp"
#include "lapilli/json.hpp"

namespace cr::app {

using Json = lapilli::json::Json;

/** AppError (server/src/error.ts)。status は HTTP の分類、code は機械可読な識別子 (任意)。 */
class AppError : public std::runtime_error {
public:
	AppError(int status, const std::string& message, std::string code = {})
	    : std::runtime_error(message), status_(status), code_(std::move(code)) {}
	[[nodiscard]] int status() const noexcept { return status_; }
	[[nodiscard]] const std::string& code() const noexcept { return code_; }

private:
	int status_;
	std::string code_;
};

/** 失効と判定できたもの (401)。 */
class Revoked : public AppError {
public:
	explicit Revoked(const std::string& message) : AppError(401, message) {}
};

struct CurrentUserState {
	std::string sub;
	std::string role;            // 有効な role (連携していれば主の role)
	std::string own_role;        // アカウント自身の users.role
	std::int64_t auth_epoch = 0;
	std::int64_t mfa_revision = 0;
	std::string access_status;   // pending | active | locked (parseAccessStatus 済み)
	std::string effective_access_status; // 連携していれば主の状態 (effectiveAccessStatus)
	std::optional<std::string> federation_subject; // 連携番号 (未連携なら nullopt)
};

bool is_uuid(std::string_view text);

/** currentUserSessionState。利用者が居ない・locked なら Revoked。 */
CurrentUserState current_user_state(io::Database& db, const std::string& user_id);

/** loadEffectiveRole + 自分の許可状態。locked でも読む (アカウントが無い・id が UUID でなければ nullopt)。 */
struct EffectiveRole {
	std::string role;              // 有効な role (pickEffectiveRole)
	std::string own_access_status; // 自分の access_status (parseAccessStatus 済み)
};
std::optional<EffectiveRole> load_effective_role(io::Database& db, const std::string& user_id);
/** isEffectiveAdmin。 */
bool is_effective_admin(io::Database& db, const std::string& user_id);

/** assertUserSessionCurrent。claims は user_access の claims (check_user_access_claims 済み)。 */
void assert_user_session_current(io::Database& db, const Config& config, const Json& claims,
                                 const std::string& service_project = {});

/** verifyToken: 署名・形 (DB に触れない) → 失効の確認。前者の失敗は Revoked("Invalid or expired token")。 */
Json verify_user_token(io::Database& db, const Config& config, std::string_view token, std::int64_t now_secs);

} // namespace cr::app

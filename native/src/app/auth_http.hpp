// Domain: authentication
// @spec 認証フロー一覧
#pragma once
#include "app/mfa.hpp"
// HTTP の認証 API (server/src/http/auth-handler.ts の handleAuthRoute と app.ts の classifyError / jsonResponse)。
//
// POST /api/auth/:action のうち、移したもの:
//   register (410)・login (tool の client_credentials / project の project_credentials、それ以外は 410)・
//   refresh・logout・verify・me (GET /api/auth/me も)。
// 知らない action は 404 (Node 版と同じ文言)。並行稼働の間は、リバースプロキシで action ごとに振り分ける (PORTING.md §6)。
//
// 呼び出しは worker のスレッドで行う (DB・Redis・bcrypt を待つ)。

#include <exception>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app/external.hpp"
#include "app/session_store.hpp"

namespace cr::app {

class ProjectRegistry;
class SessionRegistry;

struct HttpReply {
	int status = 200;
	Json body;
	std::vector<std::string> cookies;
	std::vector<std::pair<std::string, std::string>> headers;
};

struct AuthRequestCtx {
	std::optional<std::string> ip;
	std::string user_agent;
	std::string action_proof;
	std::string origin;
	std::string hostname{}, cookie_header{}, rotation_id{}, query{};
	std::optional<std::string> device_ip{};
};

struct AuthDeps {
	io::Database& db;
	SessionStore& sessions;
	const Config& config;
	/** project-launch-credential が旧世代の /ws/project 接続を閉じるのに使う (無ければ閉じない)。 */
	ProjectRegistry* projects = nullptr;
	SessionRegistry* registry = nullptr;
	/** 外部の本人確認 (OAuth 連携)。無ければ連携は使えない。 */
	External* external = nullptr;
};

struct ClassifiedError {
	int status = 500;
	std::string message;
	std::string code;
};

/** DB か Redis の例外か。文言に SQL や利用者の入力を含みうるので、利用者へは返さない。 */
bool is_storage_failure(const std::exception& err);
/** classifyError: AppError は自分の status (表に無い status は 500)、DB の例外は 500 + 固定文言、それ以外は文言で分ける。 */
ClassifiedError classify_error(const std::exception& err, bool is_development);

/** handleAuthRoute。業務エラーは例外 (AppError など) で投げる。 */
HttpReply handle_auth_route(AuthDeps& deps, const std::string& action, const std::string& body,
                            const std::string& auth_header, const AuthRequestCtx& ctx);

/** app.ts の POST /api/auth/:action: handle_auth_route を呼び、例外を classify_error で {error[, code]} にする。 */
HttpReply run_auth_route(AuthDeps& deps, const std::string& action, const std::string& body,
                         const std::string& auth_header, const AuthRequestCtx& ctx);

/** GET /api/auth/me: 失敗はすべて 401 + 文言 (Node 版と同じ)。DB / Redis の障害だけは文言を出さずに 500。 */
HttpReply run_me_get(AuthDeps& deps, const std::string& auth_header);

/** GET /.well-known/cernere-public-key の本文 ({keys: [...]}。PASETO が無効なら [])。 */
Json public_keys_body(const Config& config);

/** refresh_token の保存用ハッシュ (auth/token-hash.ts: SHA-256 の hex)。 */
std::string hash_refresh_token(const std::string& token);

/** logAuthEvent (logging/auth-logger.ts): "[auth] {ts, level, ...event}" を 1 行。*.failed / *.rejected は warn。 */
/** サービスを呼ぶための資格 (service token) の期限。 */
inline constexpr std::int64_t service_paseto_ttl_sec = 15 * 60;

void log_auth_event(const std::string& event, Json fields, const AuthRequestCtx* ctx = nullptr);

struct TokenPair {
	std::string access_token;
	std::string refresh_token;
	std::int64_t auth_epoch = 0;
	std::string role;
};

/**
 * generateTokenPair (auth/jwt.ts): 今の利用者の状態から user_access の JWT (15 分) と refresh token (UUID) を作る。
 * auth_epoch を渡せば今の値と一致すること、role は有効な role かアカウント自身の role に一致すること。
 */
/** generateAccessToken (auth/jwt.ts): 今の利用者の状態から user_access の JWT (15 分)。 */
std::string generate_access_token(io::Database& db, const Config& config, const std::string& user_id, const std::string& role,
                                  const std::optional<Json>& authentication, std::optional<std::int64_t> auth_epoch,
                                  const std::optional<std::string>& device_id);

TokenPair generate_token_pair(io::Database& db, const Config& config, const std::string& user_id, const std::string& role,
                              const std::optional<Json>& authentication, std::optional<std::int64_t> auth_epoch,
                              const std::optional<std::string>& device_id);

/** サービスが自分として呼ぶときの token (HS256)。 */
std::string generate_project_token(const Config& config, const std::string& client_id, const std::string& project_key,
                                   std::int64_t credential_generation);

/** 廃止したログイン方法への 410 (retiredLoginResult)。 */
HttpReply retired_login_result(const std::string& method);

/** ログインの結果を渡してよい相手 (動いている project の composite_origins)。project の順で、重なりは除く。 */
std::vector<std::string> composite_origins(io::Database& db, bool is_development);

} // namespace cr::app

// Domain: project-definition
// @spec WebSocket プロトコル / 経路 2: `/ws/project` (プロジェクト WS)
#pragma once
#include "app/mfa.hpp"
// /ws/project の要求の分配 (server/src/ws/project-dispatch.ts) と、project トークンの検証
// (ws/project-handler.ts resolveProjectWsAuth・project/project-credential-state.ts)。
//
// project は userId を明示して呼ぶ。project_key は接続 (トークン) に結び付いたもので、payload からは変えられない。

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>

#include "app/config.hpp"
#include "app/external.hpp"
#include "app/project_registry.hpp"
#include "io/pg.hpp"
#include "io/redis.hpp"
#include "lapilli/json.hpp"

namespace cr::app {

using Json = lapilli::json::Json;

struct ProjectClaims;

struct ProjectCommandContext {
	const std::string& project_key;
	io::Database& db;
	const Config& config;
	ProjectRegistry& projects;
	io::Redis& redis;
	External* external = nullptr;
	const ProjectClaims* verified_project = nullptr; // operator.* は接続の資格を同じ DB スナップショットで再確認する。
};

using ProjectHandler = std::function<Json(ProjectCommandContext& ctx, const Json& payload)>;

class ProjectDispatcher {
public:
	void add(const std::string& module, const std::string& action, ProjectHandler handler);
	/** 失敗は AppError / io::DbError など (呼び出し側で public_project_command_error に)。 */
	Json dispatch(ProjectCommandContext& ctx, const std::string& module, const std::string& action, const Json& payload) const;

private:
	std::map<std::string, ProjectHandler> handlers_;
};

struct ProjectClaims {
	std::string client_id;
	std::string project_key;
	std::int64_t credential_generation = 0;
	std::int64_t exp = 0;
};

/** isCurrentProjectCredential: 有効で、client_id・key・世代がすべて今の値と一致するか。 */
bool is_current_project_credential(io::Database& db, const std::string& client_id, const std::string& project_key,
                                   std::int64_t credential_generation);

/** verifyProjectToken: 署名・tokenType・クレームの形だけ (DB に触れない)。合わなければ nullopt。 */
std::optional<ProjectClaims> verify_project_token_claims(const Config& config, std::string_view token, std::int64_t now_secs);

/**
 * resolveProjectWsAuth: 署名・tokenType・クレームの形 → DB の今の資格情報との一致。
 * 合わなければ nullopt。DB の障害は投げる (Node 版は null = 401 にしていた。PORTING.md §4)。
 */
std::optional<ProjectClaims> resolve_project_auth(io::Database& db, const Config& config, const std::optional<std::string>& token,
                                                  std::int64_t now_secs);

/** publicProjectCommandError: voluptas_survey は固定文言、DB / Redis の障害は文言を出さない、それ以外は例外の文言。 */
std::string public_project_command_error(const std::string& module, const std::exception& error);

/** 失敗の種類。呼ぶ側は文言ではなくこれで分ける。 */
struct ProjectCommandFailure {
	std::string code;
	/** 要求を変えずに、時間を置いて送り直せば通りうるか。副作用が起きていないことの保証ではない。 */
	bool retryable = false;
};
ProjectCommandFailure classify_project_failure(const std::exception& error);

/** 移植済みの project コマンドを登録する。 */
std::string project_table(const std::string& slug);
/** ensureUserProjectRow: user_data の列がある project なら、利用者 (サービスへ渡す番号) の行を用意する。 */
void ensure_user_project_row(io::Database& db, const std::string& project_key, const std::string& subject);
void register_project_passkeys(ProjectDispatcher&);
void register_project_data(ProjectDispatcher& d);
void register_project_profile(ProjectDispatcher& d);
void register_project_ws_commands(ProjectDispatcher& dispatcher);

} // namespace cr::app

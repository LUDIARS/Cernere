// Domain: platform-ops
// @implements SPEC-ADMIN-BOOTSTRAP
// @spec Excubitor Vault による秘密情報の管理 / project credential CLI
#pragma once
// サーバの上の運用者が使う道具 (server/scripts/、server/src/project/vault-*.ts、server/src/auth/admin-bootstrap.ts)。
//
// DB に直接触れる 1 回限りの操作で、利用者のセッションは要らない。足りない DB / Redis の設定は、同じ PC の Excubitor の
// secret agent から受け取れる。新しい project の秘密は Excubitor の Vault へ直接入れ、画面にも記録にも出さない。

#include <filesystem>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "app/outbound.hpp"
#include "app/project_schema.hpp"
#include "core/env.hpp"
#include "core/steps.hpp"

namespace cr::app::operators {

/** そのまま画面に出してよい失敗 (値を含まない)。kind は、段の失敗の理由にする名前 (小文字とハイフン)。 */
class ToolError : public std::runtime_error {
public:
	explicit ToolError(const std::string& message, std::string kind = "refused") : std::runtime_error(message), kind_(std::move(kind)) {}
	[[nodiscard]] const std::string& kind() const noexcept { return kind_; }

private:
	std::string kind_;
};

/** EXCUBITOR_URL か EXCUBITOR_PORT の、同じ PC の管理の口 (origin)。それ以外は ToolError。 */
std::string vault_endpoint(const core::EnvSource& env);

/** required が揃っていれば env のまま。無ければ secret agent から足りないものだけを足した env を返す (ある値は変えない)。 */
core::EnvSource with_injected(const core::EnvSource& env, const std::vector<std::string>& required, const Outbound& loopback);

struct VaultTarget {
	std::string service;
	std::optional<std::string> project, prefix;
};
/** {<PREFIX>_CERNERE_CLIENT_ID, <PREFIX>_CERNERE_CLIENT_SECRET}。 */
std::pair<std::string, std::string> credential_names(const std::string& key, const std::optional<std::string>& prefix);
/** 紐付け → id → 秘密の順に入れる。途中で失敗したら ToolError。進み具合は、steps の parent の下の段で知らせる。 */
void save_credentials(const std::string& endpoint, const ProjectCredentials& credentials, const VaultTarget& target, const Outbound& loopback,
                      core::Steps& steps = core::silent_steps(), const std::string& parent = {});

struct AdminGrant {
	bool changed = false;
	int active_passkeys = 0;
};
/** 利用者を admin にし、利用の許可も済ませる。権限が変われば発行済みの token は無効になる。 */
AdminGrant grant_admin(io::Database& db, const std::string& user_id);

struct Outcome {
	std::string message; // 人が読む結果の文 (改行なし)
	Json data;           // 根の data。段のある操作だけ
};
/** 1 回の操作。失敗は例外。段のある操作 (chain_commands) は、進み具合を steps で知らせる。 */
Outcome run(const std::vector<std::string>& arguments, const core::EnvSource& env, const Outbound& loopback, core::Steps& steps = core::silent_steps());

/** 段のある操作 1 つ。--json で、子プロセスの形で動かせる。 */
struct ChainCommand {
	std::string name;                 // コマンドの名前
	std::string root;                 // 根の段の名前
	std::vector<std::string> options; // 受ける項目 ("--" を除いた引数の名前)
	std::int64_t timeout_ms = 0;
	bool cancellable = false;
};
const std::vector<ChainCommand>& chain_commands();
/** 段のある操作の項目 (camelCase の名前と文字列) を、同じ意味の引数にする。知らない名前と文字列でない値は ToolError。 */
std::vector<std::string> arguments_from(const ChainCommand& command, const Json& fields);
/** 段の失敗の理由。step は失敗した段の名前。 */
core::StepFailure step_failure(const std::exception& error, const std::string& step);
/** 使い方。 */
std::string usage();
/** 画面に出す失敗の文。値を含み得るものは決まった文に置き換える。 */
std::string failure_message(const std::exception& error);

} // namespace cr::app::operators

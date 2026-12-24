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
#include <vector>

#include "app/outbound.hpp"
#include "app/project_schema.hpp"
#include "core/env.hpp"

namespace cr::app::operators {

/** そのまま画面に出してよい失敗 (値を含まない)。 */
class ToolError : public std::runtime_error {
public:
	using std::runtime_error::runtime_error;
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
/** 紐付け → id → 秘密の順に入れる。途中で失敗したら ToolError。 */
void save_credentials(const std::string& endpoint, const ProjectCredentials& credentials, const VaultTarget& target, const Outbound& loopback);

struct AdminGrant {
	bool changed = false;
	int active_passkeys = 0;
};
/** 利用者を admin にし、利用の許可も済ませる。権限が変われば発行済みの token は無効になる。 */
AdminGrant grant_admin(io::Database& db, const std::string& user_id);

/** 1 回の操作。結果の文 (改行なし)。失敗は例外。 */
std::string run(const std::vector<std::string>& arguments, const core::EnvSource& env, const Outbound& loopback);
/** 使い方。 */
std::string usage();
/** 画面に出す失敗の文。値を含み得るものは決まった文に置き換える。 */
std::string failure_message(const std::exception& error);

} // namespace cr::app::operators

// Domain: project-data
// @implements SPEC-PROJECT-STORAGE-RESOLUTION
// @spec トークン用途・既定値・共通プロフィールの境界 / スキーマ既定値は SQL 式ではなく値
#pragma once
#include <functional>

#include "app/project_dispatch.hpp"
namespace cr::app {
std::string column_default(const std::string &value, const std::string &type);

/** 発行した資格情報の届け先。例外なら DB は変えない。 */
struct ProjectCredentials {
	std::string key, client_id, client_secret;
};
using DeliverCredentials = std::function<void(const ProjectCredentials &)>;

/** 誰が何のために定義を変えるか。既定は接続先の project 自身 (管理者所有の項目は変えられない)。 */
struct SchemaChange {
	std::string admin{};         // 管理者として変える利用者
	bool create = false;         // 登録。無効にした project なら、資格情報を変えずに有効へ戻す
	bool trusted_operator = false; // サーバの上の運用の道具。管理者として扱い、記録の利用者は空になる
	DeliverCredentials deliver{};
	bool service_connect = false; // Only the validated service_connect transaction may set connected_host.
};
Json update_schema(io::Database &, io::Redis &, const Config &, const std::string &key, Json payload, const SchemaChange &change = {});
/** 秘密を作り直す。平文は戻り値と deliver にだけ出す。 */
Json rotate_project_secret(io::Database &, const std::string &key, const DeliverCredentials &deliver = {});
} // namespace cr::app

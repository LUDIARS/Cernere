#pragma once
// アカウント連携の参照 (server/src/federation/subject.ts と policy.ts の pickServiceSubject)。

#include <optional>
#include <string>

#include "io/pg.hpp"

namespace cr::app {

struct ServiceSubject {
	std::string subject;          // サービスへ渡す利用者番号 (連携中は連携番号)
	std::string primary_user_id;  // 名前・プロフィール・許可状態の基準にするアカウント
	std::optional<std::string> federation_id;
	bool detached_founder = false; // 番号 (= 自分の id) を残したまま連携から外れた founder
};

/** resolveServiceSubject: 連携のメンバーなら連携番号と主、そうでなければ自分 (番号が他の連携に残っていれば detached)。 */
ServiceSubject resolve_service_subject(io::Database& db, const std::string& user_id);

struct ServiceIdentity {
	std::string subject;
	std::string primary_user_id;
	std::string display_name;
	std::optional<std::string> email;
	std::string role;
};

/** loadServiceIdentity: 主のアカウントが無ければ nullopt。 */
std::optional<ServiceIdentity> load_service_identity(io::Database& db, const std::string& user_id);

} // namespace cr::app

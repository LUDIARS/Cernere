// Domain: account-federation
// @spec 2 台目の端末のログインとアカウント連携 (フェデレーション) 設計 / 3. 番号の解決 (サービス境界)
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

/** primaryUserIdForSubject: サービスの利用者番号から主を引く。連携が無ければ番号自身。 */
std::string primary_user_id_for_subject(io::Database& db, const std::string& subject);

struct ServiceIdentity {
	std::string subject;
	std::string primary_user_id;
	std::string display_name;
	// メールアドレスは持たない。応答の email の欄は常に null (PORTING.md §4)。
	std::string role;
};

/** getAccessStatus: pending | active | locked (読めない値は locked)。利用者が居なければ AppError(401, "User not found")。 */
std::string get_access_status(io::Database& db, const std::string& user_id);

/**
 * requireServiceAccess: サービスへ入れるか (許可制 案 A)。locked は 403 account_locked、外れた founder は
 * 403 federation_founder_detached、主が pending なら 403 approval_required。
 */
ServiceSubject require_service_access(io::Database& db, const std::string& user_id);

/** loadServiceIdentity: 主のアカウントが無ければ nullopt。 */
std::optional<ServiceIdentity> load_service_identity(io::Database& db, const std::string& user_id);

} // namespace cr::app

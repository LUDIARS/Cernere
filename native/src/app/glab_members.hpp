// Domain: glab-membership
// @implements SPEC-GLAB-MEMBERSHIP-GITHUB
#pragma once
// GLab の組織の人と在籍の記録の読み書き、区分を変えられる人の判定。GitHub には触れない。

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "app/dispatch.hpp"
#include "app/glab.hpp"

namespace cr::app::glab {

struct Member {
	std::string user_id, display_name, org_role;
	std::optional<std::int64_t> github_id;
	std::optional<Membership> membership;
	std::optional<std::string> synced_at, sync_error;
};
/** 組織の人と記録。user があれば、その人だけ。 */
std::vector<Member> list_members(io::Database& db, const std::string& organization, const std::string& user = {});

struct Access {
	const std::string& organization;
	std::string role;
};
/** leader 以上かシステム管理者。設定が無ければ 503、権限が無ければ 403。 */
Access require_manager(const CommandContext& ctx);
/** 要求の userId。形が違えば 400。 */
std::string target_user(const Json& payload);
/** 区分を変える相手。自分なら 403。 */
std::string other_user(const CommandContext& ctx, const Json& payload);

/** 1 人の区分を変える、または今の記録を反映し直す。 */
struct Change {
	std::string organization, user;
	std::string action; // join・graduate・restore_student。空なら記録を変えず、GitHub への反映だけをやり直す
	std::string changed_by;
};
/** 記録を変え (action が空なら読むだけ)、変えた後の人を返す。人か記録が無ければ 404、だめな変更なら 409。 */
Member record_change(io::Database& db, const Change& change);
/** 反映の結果を記録に残す。error が無ければ、反映できた時刻を入れる。 */
void record_sync(io::Database& db, const Change& change, const std::optional<std::string>& error);

} // namespace cr::app::glab

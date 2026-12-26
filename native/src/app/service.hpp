// Domain: authentication
// @implements SPEC-COMPOSITE-OPERATION-GUARD
// @implements SPEC-COMPOSITE-DELEGATION
#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "app/auth_http.hpp"
#include "app/project_dispatch.hpp"
#include "io/redis.hpp"
namespace cr::app::service {
HttpReply composite_onsite(AuthDeps &, const std::string &, const std::string &, const std::string &, const AuthRequestCtx &);
std::optional<Json> onsite_step(AuthDeps &, bool, const std::string &, const std::string &, const std::string &,
                                const Json &, const std::string &);
HttpReply exchange(AuthDeps &, const Json &, const std::string &header);
HttpReply session_code(AuthDeps &, const Json &, const std::string &header);
HttpReply authority(AuthDeps &, const std::string &action, const std::string &body, const std::string &header);

/** 利用者が、呼ぶ側のサービスに入った 1 回のログイン。作った後は変わらない。 */
struct SessionLogin {
	ProjectClaims caller;
	std::string grant, binding, audience;
	std::string user, subject; // subject は、サービスに渡す user.id
	std::int64_t issued = 0, expires = 0; // epoch ミリ秒
	Json record; // 入ったときに確かめたことの記録
};
/** 呼ぶ側に結び付いた、今も有効なログインか。形が違えば 400、認めなければ 401 か 403、回数が多すぎれば 429 の AppError。 */
SessionLogin session_login(AuthDeps &, const ProjectClaims &caller, const Json &proof);
/**
 * login の利用者が、target (登録の key) の actions の全部を、呼ぶ側に今も委ねているか。だめなら AppError。
 * 返すのは target への同意の版で、同意をし直すと変わる。期限と、呼ぶ側でのログアウトは見ない (signed_out)。
 */
std::string session_delegation(AuthDeps &, const SessionLogin &, const std::string &target, const std::set<std::string> &actions);
/** ログインの順に、呼ぶ側でログアウトしたか。期限が過ぎただけなら false。 */
std::vector<bool> signed_out(io::Redis &, const std::vector<const SessionLogin *> &);
/** 利用者ごとに、session_delegation が利用者について読むものを 1 つにまとめた値。変わらなければ、確かめ直さなくてよい。いない利用者は入らない。 */
std::map<std::string, std::string> standing_marks(io::Database &, const std::vector<std::string> &users);
} // namespace cr::app::service

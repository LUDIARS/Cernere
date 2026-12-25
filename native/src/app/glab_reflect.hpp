// Domain: glab-membership
// @implements SPEC-GLAB-MEMBERSHIP-GITHUB
#pragma once
// 区分の変更を記録し、GitHub のチームへ反映するまでの 1 続きの仕事 (spec/interface/ws-user-admin.md の glab-membership.sync の木)。
// /auth の操作は最後の結果だけを、画面から始めるチェーンは段の様子も受け取る。

#include "app/glab_members.hpp"
#include "core/steps.hpp"

namespace cr::app::glab {

/**
 * {status, github}。GitHub への反映の失敗は、記録を戻さず、例外にもせず、github.kind と記録に理由を残す。
 * github が無ければ、反映は skipped になる。
 */
Json reflect(io::Database& db, GithubOrg* github, const Change& change, core::Steps& steps);

/** GitHub を呼ぶ段の失敗の理由。changes は、相手の状態を変える呼び出しか。 */
core::StepFailure github_failure(const std::exception& error, bool changes);

} // namespace cr::app::glab

// Domain: glab-membership
// @implements SPEC-GLAB-MEMBERSHIP-GITHUB
#pragma once
// 画面から始める在籍の操作 (spec/interface/ws-user-admin.md の glab_membership)。段の様子を返し、GitHub を待つ間、ほかの操作を止めない。

#include "app/chain_service.hpp"
#include "app/glab.hpp"

namespace cr::app::glab {

/** POST /api/glab-membership/{join,graduate,restore-student,sync,reconcile,apply-org-settings}。runtime は chains より長く生きること。 */
void register_chains(chain::Service& chains, Runtime& runtime);

} // namespace cr::app::glab

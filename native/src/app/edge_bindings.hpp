#pragma once
// どの project が、どの Cloudflare Access アプリの assertion を受け取ってよいか (project/edge-bindings.ts・
// edge-offboarding.ts)。/auth の edge_idp モジュール (管理者だけ。変更には操作ごとの確認が要る: action_policy)。

#include <optional>
#include <string>
#include <vector>

#include "app/dispatch.hpp"

namespace cr::app::edge {

struct Binding {
	std::string project_key;
	std::string provider;
	/** <team>.cloudflareaccess.com だけ。鍵の取得先と、利用者の cookie の送り先になる。 */
	std::string team_domain;
	std::vector<std::string> aud_tags;
	std::optional<std::string> subject_claim;
	std::vector<std::string> allowed_email_domains;
	std::string provisioning; // auto | link_only | invite_only
	std::string default_role;
	std::vector<std::string> admin_groups;
	bool fetch_identity = true;
	bool require_device_check = false;
	bool active = true;
	std::string created_at; // ISO 8601
};

/** getActiveBinding。無い・止めてあるなら nullopt (呼び出し側が拒否する)。 */
std::optional<Binding> active_binding(io::Database& db, const std::string& project_key);

/** edge_idp の全操作を登録する。 */
void register_commands(Dispatcher& dispatcher);

} // namespace cr::app::edge

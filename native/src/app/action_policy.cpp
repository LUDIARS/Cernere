// Domain: authorization
// @spec 認証フロー一覧 / 共通: Action authentication (破壊的操作の step-up)
#include "app/action_policy.hpp"

#include <array>
#include <string_view>

#include "app/command_util.hpp"
#include "lapilli/text.hpp"

namespace cr::app {

namespace {

struct RuleView {
	std::string_view action;
	const char* first;            // payload の鍵
	const char* second = nullptr; // あれば "<first>:<second>"
};

constexpr auto rules = std::to_array<RuleView>({
    {"login_alert.manage", "channel"},
    {"user_access.decide", "userId"},
    {"device_session.revoke", "deviceId"},
    {"account_recovery.issue", "userId"},
    {"account_recovery.revoke", "grantId"},
    {"account_recovery.freeze", "userId"},
    {"enterprise.save_connection", "projectKey"},
    {"enterprise.save_identity", "projectKey", "userId"},
    {"enterprise.revoke_user", "projectKey", "userId"},
    {"organization.delete", "organizationId"},
    {"member.remove", "organizationId", "userId"},
    {"member.update_role", "organizationId", "userId"},
    {"project_definition.delete", "id"},
    {"org_project.disable", "organizationId", "projectDefinitionId"},
    {"managed_project.delete", "key"},
    {"managed_project.update_schema", "key"},
    {"managed_project.rotate_secret", "key"},
    {"oidc_client.rotate_secret", "clientId"},
    {"oidc_client.update_redirect_uris", "clientId"},
    {"oidc_client.disable", "clientId"},
    {"oidc_client.update_consent", "clientId"},
    {"mcp_connector.create", "project_key"},
    {"mcp_connector.update_permissions", "connector_id"},
    {"mcp_connector.set_active", "connector_id"},
    {"mcp_grant.revoke", "grant_id"},
    {"mcp_device.register", "public_key"},
    {"mcp_device.revoke", "device_id"},
    {"service_link.register_key", "projectKey"},
    {"service_link.revoke_key", "id"},
    {"service_link.allow", "from", "to"},
    {"service_connect.relink", "host"},
    {"delegation.approve", "resource"},
    {"consent.decide", "subjectKind", "subjectKey"},
    {"consent.revoke", "subjectKind", "subjectKey"},
});

// login_alert の start / remove は宛先の追加・削除なので同じ proof。
// enterprise の accept_suggestion は対応付けの保存なので save_identity と同じ proof。
std::string proof_action(const std::string& module, const std::string& action) {
	if (module == "login_alert" && (action == "start" || action == "remove")) return "login_alert.manage";
	if (module == "enterprise" && action == "accept_suggestion") return "enterprise.save_identity";
	return module + "." + action;
}

} // namespace

std::optional<WsProofTarget> ws_proof_target(const std::string& user_id, const std::string& module, const std::string& action,
                                             const lapilli::json::Json& payload) {
	WsProofTarget target{proof_action(module, action), {}};
	if (target.action == "device_session.revoke_all") {
		target.resource = user_id;
	} else if (target.action == "user.delete_account") {
		target.resource = cmd::deletion_target(payload, user_id);
	} else if (target.action == "discord_bot.update") {
		target.resource = "settings"; // 設定は 1 行だけなので固定
	} else {
		const RuleView* found = nullptr;
		for (const auto& rule : rules) {
			if (rule.action == target.action) found = &rule;
		}
		if (found == nullptr) return std::nullopt;
		target.resource = cmd::require_str(payload, found->first);
		if (found->second != nullptr) target.resource += ":" + cmd::require_str(payload, found->second);
	}
	// 発行側 (actionTargetSchema) と同じ形: 前後の空白を除いて 1〜512 文字。
	target.resource = lapilli::text::js_trim(target.resource);
	if (target.resource.empty() || lapilli::text::to_utf16(target.resource).size() > 512) throw AppError(400, "Invalid action resource");
	return target;
}

} // namespace cr::app

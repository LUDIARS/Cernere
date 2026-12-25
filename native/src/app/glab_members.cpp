// Domain: glab-membership
// @implements SPEC-GLAB-MEMBERSHIP-GITHUB
#include "app/glab_members.hpp"

#include "app/command_util.hpp"
#include "core/integer.hpp"
#include "core/time.hpp"
#include "lapilli/text.hpp"

namespace cr::app::glab {

std::vector<Member> list_members(io::Database& db, const std::string& organization, const std::string& user) {
	io::PgParams params{organization};
	std::string where = "WHERE m.organization_id = $1";
	if (!user.empty()) {
		params.emplace_back(user);
		where += " AND m.user_id::text = $2";
	}
	const auto rows = db.query("SELECT u.id, u.display_name, m.role, u.github_id::text, g.status, " + cmd::iso("g.joined_at") + ", " + cmd::iso("g.alumni_at") + ", " +
	                               cmd::iso("g.github_synced_at") + ", g.github_sync_error FROM organization_members m JOIN users u ON u.id = m.user_id "
	                               "LEFT JOIN glab_memberships g ON g.organization_id = m.organization_id AND g.user_id = m.user_id " + where,
	                           params);
	std::vector<Member> out;
	for (const auto& r : rows.rows) {
		Member m{*r[0], r[1].value_or(""), *r[2], r[3] ? std::optional(core::require_integer<std::int64_t>(*r[3])) : std::nullopt, {}, r[7], r[8]};
		if (r[4]) m.membership = Membership{*r[4], *r[5], r[6]};
		out.push_back(std::move(m));
	}
	return out;
}

std::string target_user(const Json& payload) {
	const auto* value = cmd::field(payload, "userId");
	auto id = value != nullptr && value->is_string() ? value->get<std::string>() : std::string();
	if (id.size() != 36 || lapilli::text::ascii_lower(id).find_first_not_of("0123456789abcdef-") != std::string::npos) throw AppError(400, "userId is required");
	return id;
}

std::string other_user(const CommandContext& ctx, const Json& payload) {
	auto user = target_user(payload);
	if (user == ctx.user_id) throw AppError(403, "You cannot change your own GLab status");
	return user;
}

Access require_manager(const CommandContext& ctx) {
	if (!ctx.config.glab) throw AppError(503, "GLab membership is not configured", "glab_disabled");
	const auto& organization = ctx.config.glab->organization_id;
	if (is_effective_admin(ctx.db, ctx.user_id)) return {organization, "system_admin"};
	const auto rows = ctx.db.query("SELECT role FROM organization_members WHERE organization_id = $1 AND user_id = $2", {organization, ctx.user_id});
	const std::string role = rows.empty() ? "" : *rows.rows[0][0];
	if (role != "owner" && role != "admin" && role != "maintainer" && role != "leader") throw AppError(403, "GLab leader or above is required");
	return {organization, role};
}

Member record_change(io::Database& db, const Change& change) {
	if (change.action.empty()) {
		auto found = list_members(db, change.organization, change.user);
		if (found.empty() || !found[0].membership) throw AppError(404, "No GLab membership record");
		return std::move(found[0]);
	}
	std::optional<Member> out;
	db.transaction([&](io::Database& tx) {
		// 同じ人の区分の変更を 1 つずつにする。鍵を待つ文は、待つ前の記録を読んでしまうので、読むのは鍵を取った後の別の文で行う。
		tx.query("SELECT 1 FROM organization_members WHERE organization_id = $1 AND user_id::text = $2 FOR UPDATE", {change.organization, change.user});
		auto found = list_members(tx, change.organization, change.user);
		if (found.empty()) throw AppError(404, "Not a member of the GLab organization");
		const auto next = transition(found[0].membership, change.action, core::to_iso8601(core::now_ms()));
		tx.query("INSERT INTO glab_memberships (organization_id, user_id, status, joined_at, alumni_at, updated_by, updated_at) VALUES ($1, $2, $3, $4, $5, $6, now()) "
		         "ON CONFLICT (organization_id, user_id) DO UPDATE SET status = EXCLUDED.status, joined_at = EXCLUDED.joined_at, alumni_at = EXCLUDED.alumni_at, "
		         "updated_by = EXCLUDED.updated_by, updated_at = EXCLUDED.updated_at",
		         {change.organization, change.user, next.status, next.joined_at, next.alumni_at, change.changed_by});
		out = std::move(found[0]);
		out->membership = next;
	});
	return std::move(out).value();
}

void record_sync(io::Database& db, const Change& change, const std::optional<std::string>& error) {
	db.query("UPDATE glab_memberships SET github_sync_error = $3, github_synced_at = CASE WHEN $3::text IS NULL THEN now() ELSE github_synced_at END "
	         "WHERE organization_id = $1 AND user_id = $2", {change.organization, change.user, error});
}

} // namespace cr::app::glab

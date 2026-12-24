// Domain: project-data
// @implements SPEC-PROFILE-INPUT-BOUNDARY
#include "app/command_util.hpp"
#include "app/consent.hpp"
#include "app/federation.hpp"
#include "app/input_uuid.hpp"
#include "app/project_dispatch.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"
#include <algorithm>

namespace cr::app {
namespace {
const PermissionKeys reads{"login", "displayName", "email",     "avatarUrl", "role",
                           "bio",   "roleTitle",   "expertise", "hobbies"};
const PermissionKeys writes{"displayName", "avatarUrl", "bio", "roleTitle", "expertise", "hobbies"};
const PermissionKeys personality{"bio", "roleTitle", "expertise", "hobbies"};
bool id_ok(const Json &id) {
	if (!id.is_string())
		return false;
	return is_input_uuid(id.get_ref<const std::string&>());
}
bool list_ok(const Json &array, const PermissionKeys &allowed) {
	return array.is_array() && array.size() <= allowed.size() && std::ranges::all_of(array, [&](const Json &v) {
		       return v.is_string() && allowed.contains(v.get<std::string>());
	       });
}
Json grant(io::Database &db, const std::string &project, const std::string &subject) {
	auto rows = db.query(
	    "SELECT schema_definition->'profile_access' FROM managed_projects WHERE key=$1 AND is_active FOR SHARE",
	    {project});
	if (rows.empty())
		throw AppError(403, "Active service profile_access grant is required");
	auto g = cmd::parse_jsonb(rows.rows[0][0]);
	if (!g.is_object() || g.size() != 3 || !g.contains("read") || !g.contains("write") || !g.contains("users") ||
	    !list_ok(g.at("read"), reads) || !list_ok(g.at("write"), writes))
		throw AppError(403, "Service profile_access grant is missing or invalid");
	auto &users = g.at("users");
	if (users != "all") {
		if (!users.is_array() || users.size() > 10000 || !std::ranges::all_of(users, id_ok))
			throw AppError(403, "Service profile_access grant is missing or invalid");
		if (std::ranges::none_of(
		        users, [&](const Json &id) { return lapilli::text::ascii_lower(id.get<std::string>()) == subject; }))
			throw AppError(403, "User is outside the service profile_access grant");
	}
	return g;
}
bool short_string(const Json &v, std::size_t max) {
	return v.is_string() && lapilli::text::to_utf16(v.get_ref<const std::string &>()).size() <= max;
}
bool valid_write(const std::string &k, Json &v) {
	if (k == "displayName" && v.is_string()) {
		v = lapilli::text::js_trim(v.get<std::string>());
		return v != "" && short_string(v, 200);
	}
	if (k == "avatarUrl") {
		if (v.is_null())
			return true;
		if (!short_string(v, 2048))
			return false;
		auto url = v.get<std::string>();
		auto lower = lapilli::text::ascii_lower(url);
		return (lower.starts_with("http://") || lower.starts_with("https://")) && lapilli::url::parse(url).has_value();
	}
	if (k == "bio" || k == "roleTitle")
		return short_string(v, k == "bio" ? 10000 : 500);
	if (k == "expertise" || k == "hobbies")
		return v.is_array() && v.size() <= 100 &&
		       std::ranges::all_of(v, [](const Json &x) { return short_string(x, 500); });
	return false;
}
bool opted_out(io::Database &db, const std::string &project, const std::string &user, const std::string &subject) {
	return !db.query("SELECT 1 FROM user_data_optouts WHERE user_id IN ($1,$2) AND service_id IN ('core',$3) AND "
	                 "category_key='personality' LIMIT 1",
	                 {user, subject, project})
	            .empty();
}
Json read_profile(io::Database &db, const std::string &project, const std::string &user, const std::string &subject,
                  const Json &fields) {
	auto rows = db.query("SELECT "
	                     "u.login,u.display_name,u.avatar_url,u.role,p.user_id,p.bio,p.role_title,p.expertise,"
	                     "p.hobbies,p.privacy FROM users u LEFT JOIN user_profiles p ON p.user_id=u.id WHERE u.id=$1",
	                     {user});
	if (rows.empty())
		throw AppError(404, "User not found");
	auto &row = rows.rows[0];
	auto privacy = cmd::parse_jsonb(row[9]);
	auto denied = denied_permission_keys(db, subject, project);
	bool blocked = opted_out(db, project, user, subject);
	Json values{{"login", cmd::nullable(row[0])},
	            {"displayName", cmd::nullable(row[1])},
	            {"email", nullptr}, // 権限の名前は残し、値は常に空 (PORTING.md §4)
	            {"avatarUrl", cmd::nullable(row[2])},
	            {"role", cmd::nullable(row[3])},
	            {"bio", row[5].value_or("")},
	            {"roleTitle", row[6].value_or("")},
	            {"expertise", row[7] ? cmd::parse_jsonb(row[7]) : Json::array()},
	            {"hobbies", row[8] ? cmd::parse_jsonb(row[8]) : Json::array()}};
	Json out{{"id", subject}};
	for (auto &f : fields) {
		auto k = f.get<std::string>();
		if (personality.contains(k) && (blocked || (row[4] && (!privacy.contains(k) || privacy.at(k) != true))))
			continue;
		if (!denied.contains("profile." + k))
			out[k] = values.at(k);
	}
	return out;
}
Json write_profile(io::Database &db, const std::string &project, const std::string &user, const std::string &subject,
                   const Json &fields, const Json &p) {
	auto denied = denied_permission_keys(db, subject, project);
	if (std::ranges::any_of(fields, [&](const Json &k) { return denied.contains("profile." + k.get<std::string>()); }))
		throw AppError(403, "User did not grant this service access to these profile fields");
	bool personal =
	    std::ranges::any_of(fields, [](const Json &k) { return personality.contains(k.get<std::string>()); });
	if (personal && opted_out(db, project, user, subject))
		throw AppError(403, "User opted out of personality data updates");
	if (db.query("SELECT id FROM users WHERE id=$1 FOR UPDATE", {user}).empty())
		throw AppError(404, "User not found");
	if (p.contains("displayName") || p.contains("avatarUrl"))
		db.query(
		    "UPDATE users SET display_name=COALESCE($2::jsonb->>'displayName', display_name),display_name_source=CASE "
		    "WHEN $2::jsonb ? 'displayName' THEN 'user' ELSE display_name_source END, avatar_url=CASE WHEN $2::jsonb ? "
		    "'avatarUrl' THEN $2::jsonb->>'avatarUrl' ELSE avatar_url END,updated_at=now() WHERE id=$1",
		    {user, p.dump()});
	if (personal) {
		db.query("INSERT INTO user_profiles(user_id) VALUES($1) ON CONFLICT(user_id) DO NOTHING", {user});
		db.query("UPDATE user_profiles SET "
		         "bio=COALESCE($2::jsonb->>'bio',bio),role_title=COALESCE($2::jsonb->>'roleTitle',role_title),"
		         "expertise=COALESCE($2::jsonb->'expertise',expertise),hobbies=COALESCE($2::jsonb->'hobbies',hobbies),"
		         "updated_at=now() WHERE user_id=$1",
		         {user, p.dump()});
	}
	return Json{{"id", subject}, {"updated", fields}};
}
Json profile(ProjectCommandContext &ctx, Json p, bool write) {
	if (!p.contains("userId") || !id_ok(p.at("userId")))
		throw AppError(400, "Invalid profile request");
	auto subject = lapilli::text::ascii_lower(p.at("userId").get<std::string>());
	Json fields = Json::array();
	if (write) {
		for (auto key : {"displayName", "avatarUrl", "bio", "roleTitle", "expertise", "hobbies"})
			if (p.contains(key)) {
				if (!valid_write(key, p.at(key)))
					throw AppError(400, "Invalid profile request");
				fields.push_back(key);
			}
		if (fields.size() + 1 != p.size())
			throw AppError(400, "Invalid profile request");
		if (fields.empty())
			throw AppError(400, "No profile fields to update");
	} else if (p.size() != 1 &&
	           (p.size() != 2 || !p.contains("fields") || p.at("fields").empty() || !list_ok(p.at("fields"), reads)))
		throw AppError(400, "Invalid profile request");
	Json result;
	ctx.db.transaction([&](io::Database &tx) {
		auto user = primary_user_id_for_subject(tx, subject);
		auto g = grant(tx, ctx.project_key, subject);
		auto &allowed = g.at(write ? "write" : "read");
		if (!write)
			fields = p.contains("fields") ? p.at("fields") : allowed;
		if (fields.empty() ||
		    std::ranges::any_of(fields, [&](const Json &v) { return std::ranges::find(allowed, v) == allowed.end(); }))
			throw AppError(403, write ? "Requested profile fields are not writable by this service"
			                          : "Requested profile fields are not readable by this service");
		result = write ? write_profile(tx, ctx.project_key, user, subject, fields, p)
		               : read_profile(tx, ctx.project_key, user, subject, fields);
	});
	return result;
}
std::string required(const Json &p, const char *key) {
	auto v = cmd::field(p, key);
	if (!v || !v->is_string() || *v == "")
		throw AppError(400, std::string("Missing or invalid field: ") + key);
	return v->get<std::string>();
}
PermissionKeys claims(ProjectCommandContext &ctx, const Json &requested) {
	auto rows =
	    ctx.db.query("SELECT schema_definition->'identity_claims' FROM managed_projects WHERE key=$1 AND is_active",
	                 {ctx.project_key});
	if (rows.empty())
		throw AppError(404, "Project not found");
	auto declared = cmd::parse_jsonb(rows.rows[0][0]);
	PermissionKeys allowed;
	if (declared.is_array())
		for (auto &k : declared)
			if (k == "discord_id" || k == "discord_username")
				allowed.insert(k.get<std::string>());
	if (allowed.empty())
		throw AppError(403, "Project \"" + ctx.project_key + "\" declares no identity_claims");
	if (!requested.is_array() || requested.empty())
		return allowed;
	PermissionKeys result;
	for (auto &k : requested)
		if (k.is_string() && allowed.contains(k.get<std::string>()))
			result.insert(k.get<std::string>());
	if (result.empty())
		throw AppError(403, "Requested identity claims are not declared by project \"" + ctx.project_key + "\"");
	return result;
}
Json identity(ProjectCommandContext &ctx, const Json &p) {
	auto subject = required(p, "userId");
	auto allowed = claims(ctx, p.contains("claims") ? p.at("claims") : Json());
	auto user = primary_user_id_for_subject(ctx.db, subject);
	auto denied = denied_permission_keys(ctx.db, subject, ctx.project_key);
	auto rows = ctx.db.query("SELECT discord_id,discord_username FROM users WHERE id=$1", {user});
	Json out = Json::object();
	for (auto &k : allowed)
		out[k] = rows.empty() || denied.contains("identity_claim." + k) ? Json(nullptr) : cmd::nullable(rows.at(0, k));
	return out;
}
Json reverse_claim(ProjectCommandContext &ctx, const Json &p) {
	auto k = required(p, "claim"), value = required(p, "value");
	claims(ctx, Json::array({k}));
	auto rows = ctx.db.query(k == "discord_id" ? "SELECT id,display_name FROM users WHERE discord_id=$1 LIMIT 1"
	                                           : "SELECT id,display_name FROM users WHERE discord_username=$1 LIMIT 1",
	                         {value});
	if (rows.empty())
		return nullptr;
	auto subject = resolve_service_subject(ctx.db, *rows.rows[0][0]).subject;
	if (denied_permission_keys(ctx.db, subject, ctx.project_key).contains("identity_claim." + k))
		return nullptr;
	return Json{{"userId", subject}, {"displayName", cmd::nullable(rows.rows[0][1])}};
}
} // namespace
void register_project_profile(ProjectDispatcher &d) {
	d.add("profile", "get", [](ProjectCommandContext &ctx, const Json &p) { return profile(ctx, p, false); });
	d.add("profile", "update", [](ProjectCommandContext &ctx, const Json &p) { return profile(ctx, p, true); });
	d.add("managed_project", "get_identity_claims", identity);
	d.add("managed_project", "resolve_user_by_claim", reverse_claim);
}
} // namespace cr::app

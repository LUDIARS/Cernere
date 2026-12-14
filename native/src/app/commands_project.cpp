// /auth WS の project_definition / org_project (server/src/commands.ts projectDefCmd / orgProjectCmd)。
//
// 削除系 (project_definition.delete・org_project.disable) は action proof が要るので段階 3 まで 501。

#include "app/command_util.hpp"
#include "app/commands_self.hpp"

namespace cr::app {

namespace {

using namespace cmd;

const std::string definition_columns = "id::text AS id, code, name, data_schema::text AS data_schema, commands::text AS commands, "
                                       "plugin_repository, " +
                                       iso("created_at") + " AS created_at, " + iso("updated_at") + " AS updated_at";

/** drizzle の select() と同じキー (schema の宣言順)。 */
Json definition_json(const io::PgRows& rows, std::size_t i) {
	Json d = Json::object();
	d["id"] = rows.at(i, "id").value_or("");
	d["code"] = rows.at(i, "code").value_or("");
	d["name"] = rows.at(i, "name").value_or("");
	d["dataSchema"] = parse_jsonb(rows.at(i, "data_schema"));
	d["commands"] = parse_jsonb(rows.at(i, "commands"));
	d["pluginRepository"] = rows.at(i, "plugin_repository").value_or("");
	d["createdAt"] = rows.at(i, "created_at").value_or("");
	d["updatedAt"] = rows.at(i, "updated_at").value_or("");
	return d;
}

void require_system_admin(CommandContext& ctx) {
	if (!is_effective_admin(ctx.db, ctx.user_id)) throw AppError(403, "System admin required");
}

/** p[key] ?? fallback (null / 未指定なら fallback) を JSON 文字列に。 */
std::string json_or(const Json& p, const char* key, const Json& fallback) {
	const Json* v = field(p, key);
	return lapilli::json::stringify(v && !v->is_null() ? *v : fallback);
}

Json definition_list(CommandContext& ctx, const Json&) {
	const auto rows = ctx.db.query("SELECT " + definition_columns + " FROM project_definitions");
	Json out = Json::array();
	for (std::size_t i = 0; i < rows.size(); ++i) out.push_back(definition_json(rows, i));
	return out;
}

Json definition_get(CommandContext& ctx, const Json& p) {
	const std::string id = require_str(p, "id");
	if (!is_uuid(id)) throw AppError(404, "Project definition not found");
	const auto rows = ctx.db.query("SELECT " + definition_columns + " FROM project_definitions WHERE id = $1 LIMIT 1", {id});
	if (rows.empty()) throw AppError(404, "Project definition not found");
	return definition_json(rows, 0);
}

Json definition_create(CommandContext& ctx, const Json& p) {
	require_system_admin(ctx);
	const std::string code = require_str(p, "code");
	const std::string name = require_str(p, "name");
	const Json* plugin = field(p, "pluginRepository");
	const std::string id = random_uuid();
	try {
		ctx.db.query("INSERT INTO project_definitions (id, code, name, data_schema, commands, plugin_repository, created_at, updated_at) "
		             "VALUES ($1, $2, $3, $4::jsonb, $5::jsonb, $6, now(), now())",
		             {id, code, name, json_or(p, "dataSchema", Json::object()), json_or(p, "commands", Json::array()),
		              plugin && plugin->is_string() ? plugin->get<std::string>() : std::string()});
	} catch (const io::DbError& e) {
		// Node 版は Postgres の文言をそのまま返す。C++ 版は重複を 409 にする (PORTING.md §4)。
		if (e.sqlstate() == "23505") throw AppError(409, "Project definition code already exists");
		throw;
	}
	return Json{{"id", id}};
}

Json definition_update(CommandContext& ctx, const Json& p) {
	require_system_admin(ctx);
	const std::string id = require_str(p, "id");
	const std::string name = require_str(p, "name");
	if (!is_uuid(id)) return Json{{"ok", true}}; // 該当なし (Node 版の「0 行の更新」と同じ結果)
	io::PgParams params{id, name, json_or(p, "dataSchema", Json::object()), json_or(p, "commands", Json::array())};
	std::string sets = "name = $2, data_schema = $3::jsonb, commands = $4::jsonb, updated_at = now()";
	// optStr が undefined なら drizzle は列を書かない (元の値のまま)。
	if (const Json* plugin = field(p, "pluginRepository"); plugin && plugin->is_string()) {
		params.emplace_back(plugin->get<std::string>());
		sets += ", plugin_repository = $5";
	}
	ctx.db.query("UPDATE project_definitions SET " + sets + " WHERE id = $1", params);
	return Json{{"ok", true}};
}

std::optional<std::string> member_role(CommandContext& ctx, const std::string& org_id) {
	if (!is_uuid(org_id)) return std::nullopt;
	const auto rows = ctx.db.query("SELECT role FROM organization_members WHERE organization_id = $1 AND user_id = $2 LIMIT 1",
	                               {org_id, ctx.user_id});
	if (rows.empty()) return std::nullopt;
	return rows.at(0, "role");
}

Json org_project_list(CommandContext& ctx, const Json& p) {
	const std::string org_id = require_str(p, "organizationId");
	// requireOrgVisibility: メンバーか system admin。どちらでもなければ組織の有無も明かさない 404。
	if (!member_role(ctx, org_id) && !is_effective_admin(ctx.db, ctx.user_id)) throw AppError(404, "Organization not found");
	if (!is_uuid(org_id)) return Json::array();
	const auto rows = ctx.db.query("SELECT d.id::text AS id, d.code, d.name, d.data_schema::text AS data_schema, "
	                               "d.commands::text AS commands, d.plugin_repository, " +
	                                   iso("d.created_at") + " AS created_at, " + iso("d.updated_at") +
	                                   " AS updated_at FROM organization_projects op "
	                                   "JOIN project_definitions d ON d.id = op.project_definition_id WHERE op.organization_id = $1",
	                               {org_id});
	Json out = Json::array();
	for (std::size_t i = 0; i < rows.size(); ++i) out.push_back(definition_json(rows, i));
	return out;
}

Json org_project_enable(CommandContext& ctx, const Json& p) {
	const std::string org_id = require_str(p, "organizationId");
	// requireOrgManager: owner / admin / maintainer / leader か、非メンバーの system admin。
	const auto role = member_role(ctx, org_id);
	const bool manager = role ? (*role == "owner" || *role == "admin" || *role == "maintainer" || *role == "leader")
	                          : is_effective_admin(ctx.db, ctx.user_id);
	if (!manager) throw AppError(403, "Insufficient organization permissions");
	const std::string definition_id = require_str(p, "projectDefinitionId");
	if (!is_uuid(org_id)) throw AppError(404, "Organization not found");
	if (!is_uuid(definition_id)) throw AppError(404, "Project definition not found");
	try {
		ctx.db.query("INSERT INTO organization_projects (organization_id, project_definition_id) VALUES ($1, $2)", {org_id, definition_id});
	} catch (const io::DbError& e) {
		// Node 版は Postgres の文言をそのまま返す。C++ 版は重複を 409、参照先が無いものを 404 にする (PORTING.md §4)。
		if (e.sqlstate() == "23505") throw AppError(409, "Project is already enabled for this organization");
		if (e.sqlstate() == "23503") throw AppError(404, "Organization or project definition not found");
		throw;
	}
	return Json{{"ok", true}};
}

} // namespace

void register_project_commands(Dispatcher& d) {
	d.declare_module("project_definition", "Unknown project_definition action", true, {"delete"});
	d.add("project_definition", "list", definition_list);
	d.add("project_definition", "get", definition_get);
	d.add("project_definition", "create", definition_create);
	d.add("project_definition", "update", definition_update);

	d.declare_module("org_project", "Unknown org_project action", true, {"disable"});
	d.add("org_project", "list", org_project_list);
	d.add("org_project", "enable", org_project_enable);
}

} // namespace cr::app

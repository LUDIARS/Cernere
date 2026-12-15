#include "app/session_registry.hpp"
#include "app/service_templates.hpp"
#include "app/federation.hpp"
#include "app/project_dispatch.hpp"
#include "app/project_schema.hpp"
#include "core/bcrypt.hpp"
// /auth WS の project_definition / org_project (server/src/commands.ts projectDefCmd / orgProjectCmd)。
// 削除・無効化の action proof は Dispatcher で照合済み。

#include "app/auth_code.hpp"
#include "app/command_util.hpp"
#include "app/commands_self.hpp"
#include "core/time.hpp"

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

Json org_project_change(CommandContext& ctx, const Json& p, bool enable) {
	const std::string org_id = require_str(p, "organizationId");
	// requireOrgManager: owner / admin / maintainer / leader か、非メンバーの system admin。
	const auto role = member_role(ctx, org_id);
	const bool manager = role ? (*role == "owner" || *role == "admin" || *role == "maintainer" || *role == "leader")
	                          : is_effective_admin(ctx.db, ctx.user_id);
	if (!manager) throw AppError(403, "Insufficient organization permissions");
	const std::string definition_id = require_str(p, "projectDefinitionId");
	if (!is_uuid(org_id)) throw AppError(404, "Organization not found");
	if (!is_uuid(definition_id)) throw AppError(404, "Project definition not found");
	if (!enable) {
		ctx.db.query("DELETE FROM organization_projects WHERE organization_id=$1 AND project_definition_id=$2", {org_id, definition_id});
		return Json{{"ok", true}};
	}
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

// ── managed_project (利用者の /auth から見る一覧と詳細) ───────────

Json iso_or_null(const std::optional<std::int64_t>& ms) { return ms ? Json(core::to_iso8601(*ms)) : Json(nullptr); }

/** extractFrontendUrl: schema_definition.endpoint.frontend_url が空でない文字列なら、それ以外は null。 */
Json frontend_url(const Json& def) {
	if (!def.is_object()) return nullptr;
	const auto endpoint = def.find("endpoint");
	if (endpoint == def.end() || !endpoint->is_object()) return nullptr;
	const auto url = endpoint->find("frontend_url");
	if (url == endpoint->end() || !url->is_string() || url->get_ref<const std::string&>().empty()) return nullptr;
	return *url;
}

// The service definitions are validated at generation time. A request key is never a filesystem path.
const Json &templates() {
	static const Json definitions = lapilli::json::parse(service_templates);
	return definitions;
}
Json list_templates(CommandContext &, const Json &) {
	Json result = Json::array();
	for (auto &[key, definition] : templates().items()) {
		if (key != "_template") result.push_back(definition.at("project"));
	}
	return result;
}
Json get_template(CommandContext &, const Json &p) {
	auto key = require_str(p, "key");
	const auto &definitions = templates();
	return definitions.at(definitions.contains(key) ? key : "_template");
}

Json connections(CommandContext &ctx, const Json &p) {
	auto key = require_str(p, "projectKey");
	if (ctx.db.query("SELECT key FROM managed_projects WHERE key=$1", {key}).empty())
		throw AppError(404, "Project not found");
	auto status = ctx.projects ? ctx.projects->status(key) : ProjectStatus{};
	Json entries = Json::array();
	if (ctx.projects)
		for (auto &c : ctx.projects->connections(key))
			entries.push_back(Json{{"connectionId", c.connection_id},
			                       {"clientId", c.client_id},
			                       {"connectedAt", core::to_iso8601(c.connected_at_ms)}});
	return Json{{"connectionCount", entries.size()},
	            {"lastConnectedAt", iso_or_null(status.last_connected_at_ms)},
	            {"lastDisconnectedAt", iso_or_null(status.last_disconnected_at_ms)},
	            {"connections", entries}};
}
// Never return audit backups, undeclared columns, or a cached pre-opt-out value.
Json own_project_data(CommandContext &ctx, const Json &p, const std::string &op) {
	auto user = require_service_access(ctx.db, ctx.user_id).subject;
	bool single = op == "my_data", overview = op == "overview";
	io::PgValue filter;
	if (single)
		filter = require_str(p, "projectKey");
	Json result = Json::array();
	ctx.db.transaction([&](io::Database &db) {
		auto rows = db.query("SELECT key,name,description,storage_slug,schema_definition FROM managed_projects WHERE "
		                     "($1::text IS NULL AND is_active) OR key=$1 ORDER BY key FOR SHARE",
		                     {filter});
		if (single && rows.empty())
			throw AppError(404, "Project not found");
		for (auto &r : rows.rows) {
			auto key = *r[0], name = *r[1];
			auto def = parse_jsonb(r[4]);
			Json schema = Json::object();
			if (auto ud = field(def, "user_data"))
				if (auto cols = field(*ud, "columns"); cols && cols->is_object()) {
					for (auto &[k, v] : cols->items()) {
						if (!v.is_object() || (v.contains("_deleted") && js_truthy(v.at("_deleted"))) ||
						    k.starts_with('_') || k == "user_id" || k == "created_at" || k == "updated_at")
							continue;
						schema[k] = v;
					}
				}
			if (overview && schema.empty())
				continue;
			Json data = nullptr;
			std::size_t filled = 0;
			if (!schema.empty()) {
				auto table = project_table(r[3].value_or(""));
				if (!db.query("SELECT 1 WHERE to_regclass($1) IS NOT NULL", {table}).empty()) {
					auto values = db.query(
					    "SELECT to_jsonb(t)-'_deleted_columns' FROM " + table + " t WHERE user_id=$1 LIMIT 1", {user});
					if (!values.empty()) {
						auto raw = parse_jsonb(values.rows.front()[0]);
						data = Json::object();
						for (auto &[k, v] : schema.items()) {
							if (!raw.contains(k))
								continue;
							auto &value = raw.at(k);
							data[k] = value;
							if (!value.is_null() && value != "")
								++filled;
						}
					}
				}
			}
			if (overview) {
				auto s = ctx.projects ? ctx.projects->status(key) : ProjectStatus{};
				result.push_back(Json{{"key", key},
				                      {"name", name},
				                      {"description", r[2].value_or("")},
				                      {"isActive", true},
				                      {"totalColumns", schema.size()},
				                      {"filledColumns", filled},
				                      {"inUse", filled > 0},
				                      {"connectionCount", s.connection_count},
				                      {"lastConnectedAt", iso_or_null(s.last_connected_at_ms)},
				                      {"frontendUrl", frontend_url(def)}});
			} else
				result.push_back(Json{{"projectKey", key}, {"projectName", name}, {"schema", schema}, {"data", data}});
		}
	});
	return single ? result.at(0) : result;
}
Json managed_list(CommandContext& ctx, const Json&) {
	const auto rows = ctx.db.query("SELECT key, name, description, is_active, " + iso("created_at") +
	                               " AS created_at, schema_definition::text AS schema_definition FROM managed_projects");
	// 接続の登録簿 (このプロセスの /ws/project) から状態を足す。
	const auto status = ctx.projects ? ctx.projects->all_status() : std::map<std::string, ProjectStatus>{};
	Json out = Json::array();
	for (std::size_t i = 0; i < rows.size(); ++i) {
		const std::string key = rows.at(i, "key").value_or("");
		Json p = Json::object();
		p["key"] = key;
		p["name"] = rows.at(i, "name").value_or("");
		p["description"] = rows.at(i, "description").value_or("");
		p["isActive"] = rows.at(i, "is_active") == std::optional<std::string>("t");
		p["createdAt"] = rows.at(i, "created_at").value_or("");
		p["frontendUrl"] = frontend_url(parse_jsonb(rows.at(i, "schema_definition")));
		const auto s = status.find(key);
		p["connectionCount"] = s == status.end() ? 0 : s->second.connection_count;
		p["lastConnectedAt"] = s == status.end() ? Json(nullptr) : iso_or_null(s->second.last_connected_at_ms);
		p["lastDisconnectedAt"] = s == status.end() ? Json(nullptr) : iso_or_null(s->second.last_disconnected_at_ms);
		out.push_back(std::move(p));
	}
	return out;
}

/** user_data.columns を module ごとに ({name, type, description}。無い項目はキーごと出さない)。 */
Json columns_by_module(const Json& def) {
	Json out = Json::object();
	if (!def.is_object()) return out;
	const auto user_data = def.find("user_data");
	if (user_data == def.end() || !user_data->is_object()) return out;
	const auto columns = user_data->find("columns");
	if (columns == user_data->end() || !columns->is_object()) return out;
	for (const auto& [name, col] : columns->items()) {
		std::string module = "default";
		Json entry{{"name", name}};
		if (col.is_object()) {
			if (const auto m = col.find("module"); m != col.end() && !m->is_null()) module = m->is_string() ? m->get<std::string>() : m->dump();
			if (const auto t = col.find("type"); t != col.end()) entry["type"] = *t;
			if (const auto d = col.find("description"); d != col.end()) entry["description"] = *d;
		}
		if (!out.contains(module)) out[module] = Json::array();
		out[module].push_back(std::move(entry));
	}
	return out;
}

Json managed_get(CommandContext& ctx, const Json& p) {
	const std::string key = require_str(p, "key");
	const auto rows = ctx.db.query("SELECT key, name, description, client_id, schema_definition::text AS schema_definition, is_active, " +
	                                   iso("created_at") + " AS created_at, " + iso("updated_at") +
	                                   " AS updated_at FROM managed_projects WHERE key = $1 LIMIT 1",
	                               {key});
	if (rows.empty()) throw AppError(404, "Project not found");
	const Json def = parse_jsonb(rows.at(0, "schema_definition"));
	Json out = Json::object();
	out["key"] = rows.at(0, "key").value_or("");
	out["name"] = rows.at(0, "name").value_or("");
	out["description"] = rows.at(0, "description").value_or("");
	out["clientId"] = rows.at(0, "client_id").value_or("");
	out["schemaDefinition"] = def;
	out["columnsByModule"] = columns_by_module(def);
	out["isActive"] = rows.at(0, "is_active") == std::optional<std::string>("t");
	out["createdAt"] = rows.at(0, "created_at").value_or("");
	out["updatedAt"] = rows.at(0, "updated_at").value_or("");
	return out;
}

// org/role-policy.ts. A membership takes precedence over a system role.
int rank_of(const std::string &role) {
	if (role == "owner")
		return 4;
	if (role == "maintainer" || role == "admin")
		return 3;
	if (role == "leader")
		return 2;
	if (role == "member")
		return 1;
	return 0;
}
const std::string org_columns =
    "o.id,o.name,o.slug,o.description,o.created_by," + iso("o.created_at") + "," + iso("o.updated_at");

Json org_json(const std::vector<io::PgValue> &r) {
	return Json{{"id", *r[0]}, {"name", *r[1]}, {"slug", *r[2]}, {"description", *r[3]},
	            {"createdBy", *r[4]}, {"createdAt", *r[5]}, {"updatedAt", *r[6]}};
}

Json org_list(CommandContext &ctx, const Json &) {
	auto rows = ctx.db.query("SELECT " + org_columns + ",m.role FROM organizations o JOIN organization_members m "
	                         "ON m.organization_id=o.id WHERE m.user_id=$1", {ctx.user_id});
	auto out = Json::array();
	for (const auto &r : rows.rows) {
		if (!rank_of(*r[7]))
			continue;
		auto org = org_json(r);
		org["myRole"] = *r[7];
		out.push_back(std::move(org));
	}
	return out;
}

Json org_write(CommandContext &ctx, const Json &p, bool create) {
	require_system_admin(ctx);
	auto id = create ? random_uuid() : require_str(p, "organizationId");
	auto name = require_str(p, "name");
	auto desc = field(p, "description");
	io::PgValue description;
	if (desc && desc->is_string())
		description = desc->get<std::string>();
	if (!create) {
		if (!is_uuid(id))
			throw AppError(404, "Organization not found");
		ctx.db.query("UPDATE organizations SET name=$2,description=coalesce($3,description),updated_at=now() "
		             "WHERE id=$1", {id, name, description});
		return Json{{"ok", true}};
	}
	auto slug = require_str(p, "slug");
	Json out;
	ctx.db.transaction([&](io::Database &tx) {
		auto rows = tx.query("INSERT INTO organizations AS o(id,name,slug,description,created_by) "
		                     "VALUES($1,$2,$3,$4,$5) RETURNING " + org_columns,
		                     {id, name, slug, description.value_or(""), ctx.user_id});
		tx.query("INSERT INTO organization_members(organization_id,user_id,role) VALUES($1,$2,'owner')",
		         {id, ctx.user_id});
		out = org_json(rows.rows.at(0));
		out.erase("updatedAt");
	});
	return out;
}

// Serialize visibility checks with role changes. A local membership takes precedence over system admin.
int org_rank(io::Database &tx, const std::string &id, const std::string &user, bool write) {
	auto row = tx.query("SELECT role FROM organization_members WHERE organization_id=$1 AND user_id=$2 FOR SHARE",
	                    {id, user});
	if (!row.empty()) {
		int rank = rank_of(*row.rows.front()[0]);
		if (rank || write)
			return rank;
		throw AppError(404, "Organization not found");
	}
	if (is_effective_admin(tx, user))
		return 5;
	if (write)
		throw AppError(403, "Insufficient organization permissions");
	throw AppError(404, "Organization not found");
}

Json org_view(CommandContext &ctx, const Json &p, std::string_view action) {
	auto id = require_str(p, "organizationId");
	if (!is_uuid(id))
		throw AppError(404, "Organization not found");
	Json out = Json::array();
	ctx.db.transaction([&](io::Database &tx) {
		// Also serialize the non-member administrator case with member.add.
		tx.query("SELECT id FROM organizations WHERE id=$1 FOR SHARE", {id});
		auto rank = org_rank(tx, id, ctx.user_id, false);
		if (action == "get") {
			auto rows = tx.query("SELECT " + org_columns + " FROM organizations o WHERE o.id=$1", {id});
			if (rows.empty())
				throw AppError(404, "Organization not found");
			out = org_json(rows.rows.front());
			return;
		}
		if (action == "presence") {
			if (!ctx.presence)
				throw AppError(501, "Organization presence is not available in this server build");
			auto rows = tx.query("SELECT user_id FROM organization_members WHERE organization_id=$1", {id});
			for (const auto &r : rows.rows)
				out.push_back(Json{{"userId", *r[0]}, {"online", ctx.presence->is_online(*r[0])}});
			return;
		}
		std::string columns = "m.user_id,m.role," + iso("m.joined_at") + ",u.login,u.display_name,u.avatar_url";
		if (rank >= 2)
			columns += ",u.email";
		auto rows = tx.query("SELECT " + columns + " FROM organization_members m JOIN users u ON u.id=m.user_id "
		                     "WHERE m.organization_id=$1", {id});
		for (const auto &r : rows.rows) {
			Json item{{"userId", *r[0]}, {"role", *r[1]}, {"joinedAt", *r[2]}, {"login", nullable(r[3])},
			          {"displayName", nullable(r[4])}, {"avatarUrl", nullable(r[5])}};
			if (rank >= 2)
				item["email"] = nullable(r[6]);
			out.push_back(std::move(item));
		}
	});
	return out;
}

Json add_member(CommandContext &ctx, const Json &p) {
	auto org = require_str(p, "organizationId"), target = require_str(p, "userId");
	auto value = field(p, "role");
	auto role = value && value->is_string() ? value->get<std::string>() : "member";
	if (!is_uuid(org) || !is_uuid(target))
		throw AppError(403, "Insufficient organization permissions");
	ctx.db.transaction([&](io::Database &tx) {
		tx.query("SELECT id FROM organizations WHERE id=$1 FOR UPDATE", {org});
		int rank = org_rank(tx, org, ctx.user_id, true);
		if (rank < 2)
			throw AppError(403, "Insufficient organization permissions");
		if (!rank_of(role))
			throw AppError(403, "Unknown organization role: " + role);
		if (rank_of(role) > rank)
			throw AppError(403, "Cannot assign a role above your own");
		tx.query("INSERT INTO organization_members(organization_id,user_id,role) VALUES($1,$2,$3)",
		         {org, target, role});
	});
	return Json{{"ok", true}};
}

void revoke_facility(io::Database &tx, const std::string &user, const std::string &org) {
	tx.query("SELECT pg_advisory_xact_lock(hashtextextended('face-consent:'||$1::uuid::text,0))", {user});
	tx.query("UPDATE face_consents SET revoked_at=now() WHERE user_id=$1 AND facility_id=$2 AND revoked_at IS NULL",
	         {user, org});
	tx.query(
	    "INSERT INTO face_revocations(id,user_id,facility_id,reason) VALUES(gen_random_uuid(),$1,$2,'left_facility')",
	    {user, org});
}
Json delete_organization(CommandContext &ctx, const Json &p) {
	require_system_admin(ctx);
	auto org = require_str(p, "organizationId");
	if (!is_uuid(org))
		throw AppError(404, "Organization not found");
	ctx.db.transaction([&](io::Database &tx) {
		tx.query("SELECT id FROM organizations WHERE id=$1 FOR UPDATE", {org});
		auto affected =
		    tx.query("SELECT DISTINCT user_id FROM face_consents WHERE facility_id=$1 ORDER BY user_id", {org});
		for (auto &row : affected.rows)
			revoke_facility(tx, *row[0], org);
		tx.query("DELETE FROM organizations WHERE id=$1", {org});
	});
	return Json{{"ok", true}};
}
Json change_member(CommandContext &ctx, const Json &p, bool remove) {
	auto org = require_str(p, "organizationId"), target = require_str(p, "userId");
	auto role = remove ? std::string() : require_str(p, "role");
	if (!is_uuid(org) || !is_uuid(target))
		throw AppError(404, "Member not found");
	ctx.db.transaction([&](io::Database &tx) {
		tx.query("SELECT id FROM organizations WHERE id=$1 FOR UPDATE", {org});
		auto membership = [&](const std::string &user) {
			auto rows =
			    tx.query("SELECT role FROM organization_members WHERE organization_id=$1 AND user_id=$2 FOR UPDATE",
			             {org, user});
			return rows.empty() ? std::string() : *rows.rows[0][0];
		};
		if (!remove || target != ctx.user_id) {
			auto actor = membership(ctx.user_id);
			int rank = actor.empty() && is_effective_admin(tx, ctx.user_id) ? 5 : rank_of(actor);
			auto current = membership(target);
			if (current.empty())
				throw AppError(404, "Member not found");
			if (rank < 2)
				throw AppError(403, "Insufficient organization permissions");
			if (!remove) {
				if (!rank_of(role))
					throw AppError(403, "Unknown organization role: " + role);
				if (rank_of(role) > rank)
					throw AppError(403, "Cannot assign a role above your own");
			}
			if (rank_of(current) > rank)
				throw AppError(403, remove ? "Cannot remove a member ranked above you"
				                           : "Cannot change a member ranked above you");
		}
		if (remove) {
			revoke_facility(tx, target, org);
			tx.query("DELETE FROM organization_members WHERE organization_id=$1 AND user_id=$2", {org, target});
		} else
			tx.query("UPDATE organization_members SET role=$3 WHERE organization_id=$1 AND user_id=$2",
			         {org, target, role});
	});
	return Json{{"ok", true}};
}

} // namespace

void register_project_commands(Dispatcher &d) {
	d.declare_module("organization", "Unknown organization action", true, {});
	d.add("organization", "list", org_list);
	for (const auto *op : {"get", "presence"})
		d.add("organization", op, [op](CommandContext &ctx, const Json &p) { return org_view(ctx, p, op); });
	d.add("organization", "create", [](CommandContext &ctx, const Json &p) { return org_write(ctx, p, true); });
	d.add("organization", "update", [](CommandContext &ctx, const Json &p) { return org_write(ctx, p, false); });
	d.add("organization", "delete", delete_organization);
	d.declare_module("member", "Unknown member action", true, {});
	d.add("member", "list", [](CommandContext &ctx, const Json &p) { return org_view(ctx, p, "members"); });
	d.add("member", "add", add_member);
	d.add("member", "remove", [](CommandContext &ctx, const Json &p) { return change_member(ctx, p, true); });
	d.add("member", "update_role", [](CommandContext &ctx, const Json &p) { return change_member(ctx, p, false); });
	d.declare_module("managed_project", "Unknown managed_project action", true, {});
	d.add("managed_project", "templates", list_templates);
	d.add("managed_project", "get_template", get_template);
	d.add("managed_project", "register", [](CommandContext &ctx, const Json &p) {
		require_system_admin(ctx);
		auto meta = field(p, "project");
		if (!meta || !meta->is_object()) throw AppError(400, "Invalid project definition: project");
		return update_schema(ctx.db, ctx.sessions.redis(), ctx.config, require_str(*meta, "key"), p, ctx.user_id, true);
	});
	d.add("managed_project", "connections", connections);
	for (std::string op : {"my_data", "my_data_all", "overview"})
		d.add("managed_project", op, [op](CommandContext &ctx, const Json &p) { return own_project_data(ctx, p, op); });
	d.add("managed_project", "list", managed_list);
	d.add("managed_project", "update_schema", [](CommandContext &ctx, const Json &p) {
		require_system_admin(ctx);
		return update_schema(ctx.db, ctx.sessions.redis(), ctx.config, require_str(p, "key"), p, ctx.user_id);
	});
	d.add("managed_project", "delete", [](CommandContext &ctx, const Json &p) {
		require_system_admin(ctx);
		auto key = require_str(p, "key");
		if (ctx.db
		        .query("UPDATE managed_projects SET is_active=false,updated_at=now() WHERE key=$1 RETURNING key", {key})
		        .empty())
			throw AppError(404, "Project not found");
		return Json{{"message", "Project deactivated"}, {"key", key}};
	});
	d.add("managed_project", "rotate_secret", [](CommandContext &ctx, const Json &p) {
		require_system_admin(ctx);
		auto key = require_str(p, "key"), secret = random_uuid();
		auto row = ctx.db.query(
		    "UPDATE managed_projects SET client_secret_hash=$2,updated_at=now() WHERE key=$1 RETURNING client_id",
		    {key, core::bcrypt::hash(secret, 12)});
		if (row.empty())
			throw AppError(404, "Project not found");
		return Json{{"message", "Project secret rotated"},
		            {"key", key},
		            {"clientId", *row.rows[0][0]},
		            {"clientSecret", secret}};
	});
	d.add("managed_project", "definition_history", [](CommandContext &ctx, const Json &p) {
		auto rows = ctx.db.query("SELECT id,version,definition,applied_by," + iso("created_at") +
		                             " FROM project_definition_history WHERE project_key=$1 ORDER BY version DESC",
		                         {require_str(p, "key")});
		Json out = Json::array();
		for (auto &r : rows.rows)
			out.push_back(Json{{"id", *r[0]},
			                   {"version", std::stoi(*r[1])},
			                   {"definition", parse_jsonb(r[2])},
			                   {"appliedBy", nullable(r[3])},
			                   {"createdAt", *r[4]}});
		return out;
	});
	// The destination starts PKCE. The dashboard only returns a registered URL.
	d.add("managed_project", "open_url", [](CommandContext &ctx, const Json &p) {
		const auto project = managed_get(ctx, Json{{"key", require_str(p, "projectKey")}});
		if (project.at("isActive") != true)
			throw AppError(400, "Project is inactive");
		const Json url = frontend_url(project.at("schemaDefinition"));
		if (url.is_null())
			throw AppError(400, "Project has no frontend_url configured");
		project_composite_target(ctx.db, ctx.config, project.at("clientId").get<std::string>(), url.get<std::string>());
		return Json{{"url", url}};
	});
	d.add("managed_project", "get", managed_get);

	d.declare_module("project_definition", "Unknown project_definition action", true, {});
	d.add("project_definition", "delete", [](CommandContext& ctx, const Json& p) {
		require_system_admin(ctx);
		const auto id = require_str(p, "id");
		if (!is_uuid(id)) throw AppError(404, "Project definition not found");
		ctx.db.query("DELETE FROM project_definitions WHERE id=$1", {id});
		return Json{{"ok", true}};
	});
	d.add("project_definition", "list", definition_list);
	d.add("project_definition", "get", definition_get);
	d.add("project_definition", "create", definition_create);
	d.add("project_definition", "update", definition_update);

	d.declare_module("org_project", "Unknown org_project action", true, {});
	d.add("org_project", "list", org_project_list);
	d.add("org_project", "enable", [](CommandContext& ctx, const Json& p) { return org_project_change(ctx, p, true); });
	d.add("org_project", "disable", [](CommandContext& ctx, const Json& p) { return org_project_change(ctx, p, false); });
}

} // namespace cr::app

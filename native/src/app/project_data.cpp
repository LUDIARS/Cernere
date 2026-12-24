// Domain: project-data
// @spec WebSocket プロトコル / クロスプロジェクト user data
#include "app/sharing.hpp"
#include "app/command_util.hpp"
#include "app/consent.hpp"
#include "app/project_dispatch.hpp"
#include "core/time.hpp"
#include "io/redis.hpp"
#include "lapilli/text.hpp"
#include <algorithm>
#include <cmath>
#include <map>
#include <regex>

namespace cr::app {
namespace {
const Json &get(const Json &p, const char *key) {
	static const Json null = nullptr;
	auto it = p.find(key);
	return it == p.end() ? null : *it;
}
std::string str(const Json &p, const char *key) {
	auto &v = get(p, key);
	return v.is_string() ? v.get<std::string>() : "";
}
struct Storage {
	std::string key, table;
	Json columns, shares, claims;
};
Storage load(io::Database &db, const std::string &key) {
	auto r = db.query(
	    "SELECT storage_slug,schema_definition FROM managed_projects WHERE key=$1 AND is_active FOR SHARE", {key});
	if (r.empty())
		throw AppError(404, "Project not found");
	auto def = cmd::parse_jsonb(r.rows[0][1]);
	return {key, project_table(r.rows[0][0].value_or("")), get(get(def, "user_data"), "columns"),
	        get(def, "data_sharing"), get(def, "identity_claims")};
}
bool contains(const Json &array, const std::string &name) {
	return array.is_array() && std::ranges::find(array, Json(name)) != array.end();
}
bool active(const Storage &s, const std::string &k) {
	return s.columns.contains(k) && s.columns.at(k).is_object() && !cmd::js_truthy(get(s.columns.at(k), "_deleted"));
}
std::string column(const std::string &k, bool list = false) {
	static const std::regex safe("[a-zA-Z][a-zA-Z0-9_:]*"), identifier("[a-zA-Z_][a-zA-Z0-9_]*");
	static const PermissionKeys reserved{"select", "insert", "update", "delete", "drop",  "alter", "create",
	                                     "table",  "from",   "where",  "user",   "users", "grant", "revoke"};
	if (k.empty() || k.size() > 63 || !std::regex_match(k, list ? identifier : safe) || k == "user_id" ||
	    k == "created_at" || k == "updated_at" || (list && reserved.contains(lapilli::text::ascii_lower(k))))
		throw AppError(400, "Invalid column name: " + k);
	return "\"" + k + "\"";
}
const Json &grant(const Storage &s, const std::string &caller, bool write) {
	if (s.shares.is_array())
		for (auto &share : s.shares) {
			auto access = str(share, "access");
			if (str(share, "project_key") == caller && (access == "readwrite" || (!write && access == "read")))
				return share;
		}
	throw AppError(403, "Project \"" + caller + "\" has no " + (write ? "readwrite " : "") +
	                        "data_sharing grant on project \"" + s.key + "\"");
}
} // namespace
bool share_permits(const Json &share, const Json &def, const std::string &k) {
	auto &modules = get(share, "modules");
	if (share.contains("modules") &&
	    (!modules.is_array() || (!modules.empty() && !contains(modules, str(def, "module")))))
		return false;
	return !share.contains("columns") || contains(get(share, "columns"), k);
}
namespace {
using Names = std::vector<std::string>;
Names names(const Json &p, const char *field) {
	Names out;
	auto &a = get(p, field);
	if (a.is_array())
		for (auto &k : a) {
			if (!k.is_string())
				throw AppError(400, std::string(field) + " must be an array of strings");
			out.push_back(k.get<std::string>());
		}
	return out;
}
Names all_columns(const Storage &s) {
	Names out;
	if (s.columns.is_object())
		for (auto &[k, v] : s.columns.items())
			if (active(s, k))
				out.push_back(k);
	return out;
}
std::string join(const Names &cols) {
	std::string result;
	for (auto &c : cols) {
		if (!result.empty())
			result += ", ";
		result += c;
	}
	return result;
}
io::PgValue param(const Json &v, const std::string &type = {}) {
	if (type == "json" || type == "jsonb")
		return v.dump();
	if (v.is_null())
		return {};
	if (v.is_string())
		return v.get<std::string>();
	return v.dump();
}
// postgres.js returns int8 as a string and Date as ISO UTC. Return each other value as JSON.
std::string project(const Storage &s, const std::string &k, bool list) {
	auto name = "d." + column(k, list);
	auto type = str(s.columns.at(k), "type");
	if (type == "timestamp")
		name = cmd::iso(name);
	if (type == "bigint")
		name += "::text";
	return "to_jsonb(" + name + ")";
}
bool blocked(const Storage &s, const std::string &k, const PermissionKeys &denied) {
	auto module = str(s.columns.at(k), "module");
	return !module.empty() && denied.contains("user_data.module:" + module);
}
Json read(io::Database &db, const Storage &s, const std::string &caller, const std::string &user, const Json &p) {
	auto cols = names(p, "columns");
	if (cols.empty())
		cols = all_columns(s);
	const Json *share = caller == s.key ? nullptr : &grant(s, caller, false);
	auto denied = denied_permission_keys(db, user, s.key);
	Names projection, keys;
	Json out = Json::object();
	for (auto &k : cols) {
		if (!active(s, k) || (share && !share_permits(*share, s.columns.at(k), k)) || out.contains(k))
			continue;
		out[k] = nullptr;
		if (blocked(s, k, denied))
			continue;
		projection.push_back(project(s, k, false));
		keys.push_back(k);
	}
	if (keys.empty())
		return out;
	auto rows = db.query("SELECT " + join(projection) + " FROM " + s.table + " d WHERE d.user_id=$1", {user});
	if (!rows.empty())
		for (std::size_t i = 0; i < keys.size(); ++i)
			out[keys[i]] = cmd::parse_jsonb(rows.rows[0][i]);
	return out;
}
Json write(io::Database &db, const Storage &s, const std::string &caller, const std::string &user, const Json &data) {
	if (caller != s.key && data.empty())
		throw AppError(400, "No columns to update");
	const Json *share = caller == s.key ? nullptr : &grant(s, caller, true);
	Names keys, denied_keys, cols, updates, values;
	io::PgParams args{user};
	for (auto &[k, v] : data.items()) {
		if (!active(s, k) || (share && !share_permits(*share, s.columns.at(k), k))) {
			if (share)
				denied_keys.push_back(k);
			continue;
		}
		keys.push_back(k);
	}
	if (!denied_keys.empty())
		throw AppError(403, "Columns are not writable through data_sharing: " + join(denied_keys));
	if (keys.empty())
		throw AppError(400, "No valid columns to update");
	auto denied = denied_permission_keys(db, user, s.key);
	for (auto &k : keys) {
		auto &def = s.columns.at(k);
		if (blocked(s, k, denied))
			throw AppError(400,
			               "User has opted out of module \"" + str(def, "module") + "\" for project \"" + s.key + "\"");
		auto quoted = column(k);
		cols.push_back(quoted);
		updates.push_back(quoted + "=EXCLUDED." + quoted);
		args.push_back(param(data.at(k), str(def, "type")));
		values.push_back("$" + std::to_string(args.size()));
	}
	db.query("INSERT INTO " + s.table + "(user_id," + join(cols) + ",created_at,updated_at) VALUES($1," + join(values) +
	             ",now(),now()) ON CONFLICT(user_id) DO UPDATE SET " + join(updates) + ",updated_at=now()",
	         args);
	return Json{{"ok", true}, {"updated", keys}};
}
Json clear(io::Database &db, const Storage &s, const std::string &user, const Json &p) {
	Names keys, sets;
	for (auto &k : names(p, "columns"))
		if (active(s, k)) {
			keys.push_back(k);
			sets.push_back(column(k) + "=NULL");
		}
	if (!sets.empty())
		db.query("UPDATE " + s.table + " SET " + join(sets) + ",updated_at=now() WHERE user_id=$1", {user});
	return Json{{"ok", true}, {"deleted", keys}};
}
Json list(const Storage &s, io::Database &db, const Json &p) {
	auto cols = names(p, "columns"), claims = names(p, "claims");
	auto &where = get(p, "where");
	auto &at = get(p, "activeAt");
	auto &count = get(p, "limit");
	if (!where.is_null() && !where.is_object())
		throw AppError(400, "where must be an object");
	for (auto &value : where)
		if (value.is_structured())
			throw AppError(400, "where values must be string, number, boolean, or null");
	if (!at.is_null()) {
		if (!at.is_object())
			throw AppError(400, "activeAt must be an object");
		if (str(at, "column").empty())
			throw AppError(400, "activeAt.column is required");
		if (at.contains("at") && !core::parse_iso8601(str(at, "at")))
			throw AppError(400, "activeAt.at must be a valid timestamp");
	}
	double limit = count.is_number() ? count.get<double>() : 200;
	if (limit != std::trunc(limit))
		throw AppError(400, "limit must be an integer");
	if (cols.empty())
		cols = all_columns(s);
	if (cols.empty())
		return Json::array();
	auto declared = [&](const std::string &k) {
		if (!active(s, k))
			throw AppError(400, "Column \"" + k + "\" is not declared by project \"" + s.key + "\"");
		return "d." + column(k, true);
	};
	io::PgParams args;
	// 拒否はサービスに見せている利用者の番号で見る。主のアカウントでは見ない。
	auto is_refused = [&](const std::string &category) {
		args.push_back(s.key);
		auto service = "$" + std::to_string(args.size());
		args.push_back(category);
		return "EXISTS(SELECT 1 FROM user_data_optouts o WHERE o.user_id=d.user_id AND o.service_id=" + service +
		       " AND o.category_key=$" + std::to_string(args.size()) + ")";
	};
	// 列の module を利用者が断っているか。module の無い列は空。
	std::map<std::string, std::string> refused_modules;
	auto module_refused = [&](const std::string &k) -> std::string {
		auto module = str(s.columns.at(k), "module");
		if (module.empty())
			return {};
		auto known = refused_modules.find(module);
		if (known == refused_modules.end())
			known = refused_modules.emplace(module, is_refused("module:" + module)).first;
		return known->second;
	};
	Names projection{"d.user_id", "u.display_name"};
	for (auto &k : cols) {
		declared(k);
		if (k == "userId" || k == "displayName")
			throw AppError(400, "Invalid column name: " + k);
		auto refused = module_refused(k);
		auto value = project(s, k, true);
		projection.push_back(refused.empty() ? value : "CASE WHEN " + refused + " THEN NULL ELSE " + value + " END");
	}
	for (auto &c : claims) {
		if ((c != "discord_id" && c != "discord_username") || !contains(s.claims, c))
			throw AppError(403, "Identity claim \"" + c + "\" is not declared by project \"" + s.key + "\"");
		projection.push_back("CASE WHEN " + is_refused("consent:identity_claim." + c) + " THEN NULL ELSE u." +
		                     column(c, true) + " END");
	}
	std::string filter;
	// 断った module の列で絞ったときは、その人を結果に入れない (値の有無が条件から分からないように)。
	auto skip_refused = [&](const std::string &k) {
		if (auto refused = module_refused(k); !refused.empty())
			filter += " AND NOT " + refused;
	};
	for (auto &[k, v] : where.items()) {
		auto name = declared(k);
		skip_refused(k);
		filter += " AND " + name;
		if (v.is_null())
			filter += " IS NULL";
		else {
			args.push_back(param(v));
			filter += "=$" + std::to_string(args.size());
		}
	}
	if (at.is_object()) {
		auto k = str(at, "column"), name = declared(k);
		if (str(s.columns.at(k), "type") != "timestamp")
			throw AppError(400, "activeAt requires a timestamp column, got \"" + k + "\"");
		skip_refused(k);
		std::string stamp = "now()";
		if (at.contains("at")) {
			args.push_back(str(at, "at"));
			stamp = "$" + std::to_string(args.size()) + "::timestamptz";
		}
		filter += " AND (" + name + " IS NULL OR " + name + ">" + stamp + ")";
	}
	auto rows = db.query("SELECT " + join(projection) + " FROM " + s.table +
	                         " d LEFT JOIN account_federations f ON f.subject_id=d.user_id JOIN users u ON "
	                         "u.id=coalesce(f.primary_user_id,d.user_id) WHERE true" +
	                         filter + " LIMIT " + std::to_string(static_cast<int>(std::clamp(limit, 1., 1000.))),
	                     args);
	Json result = Json::array();
	for (auto &row : rows.rows) {
		Json item{{"userId", *row[0]}, {"displayName", cmd::nullable(row[1])}};
		std::size_t i = 2;
		for (auto &k : cols)
			item[k] = cmd::parse_jsonb(row[i++]);
		for (auto &k : claims)
			item[k] = cmd::nullable(row[i++]);
		result.push_back(std::move(item));
	}
	return result;
}
Json command(ProjectCommandContext &ctx, const Json &p, std::string_view op) {
	auto user = str(p, "userId");
	if (op != "list" && user.empty())
		throw AppError(400, "Missing or invalid field: userId");
	if (op == "set" && !get(p, "data").is_object())
		throw AppError(400, "Missing or invalid field: data");
	auto key = str(p, "targetProjectKey");
	if (key.empty() || op == "list" || op == "delete")
		key = ctx.project_key;
	Json result;
	ctx.db.transaction([&](io::Database &tx) {
		auto storage = load(tx, key);
		if (op == "list")
			result = list(storage, tx, p);
		else if (op == "get")
			result = read(tx, storage, ctx.project_key, user, p);
		else if (op == "set")
			result = write(tx, storage, ctx.project_key, user, p.at("data"));
		else
			result = clear(tx, storage, user, p);
	});
	if (op == "set" || (op == "delete" && !result.at("deleted").empty()))
		ctx.redis.del({"project_data:" + user + ":" + key});
	return result;
}
} // namespace
std::string project_table(const std::string &slug) {
	static const std::regex valid("[a-z][a-z0-9_]{1,49}");
	if (slug.size() > 50 || !std::regex_match(slug, valid))
		throw AppError(500, "Project storage configuration is invalid");
	return "\"project_data_" + slug + "\"";
}
void ensure_user_project_row(io::Database &db, const std::string &project_key, const std::string &subject) {
	const auto project = db.query("SELECT storage_slug FROM managed_projects WHERE key=$1 AND is_active AND "
	                              "EXISTS(SELECT 1 FROM jsonb_each(schema_definition->'user_data'->'columns') c WHERE "
	                              "(c.value->>'_deleted') IS DISTINCT FROM 'true')",
	                              {project_key});
	if (!project.empty())
		db.query("INSERT INTO " + project_table(*project.rows[0][0]) + "(user_id) VALUES($1) ON CONFLICT(user_id) DO NOTHING",
		         {subject});
}
void register_project_data(ProjectDispatcher &d) {
	for (std::string op : {"get", "set", "delete", "list"})
		d.add("managed_project", op + "_user_data",
		      [op](ProjectCommandContext &ctx, const Json &p) { return command(ctx, p, op); });
}
} // namespace cr::app

// Domain: project-data
// @implements SPEC-PROJECT-STORAGE-RESOLUTION
// @spec トークン用途・既定値・共通プロフィールの境界 / スキーマ既定値は SQL 式ではなく値
#include "core/bcrypt.hpp"
#include "app/session_store.hpp"
#include <algorithm>
// server/src/project/{schema,schema-migrator,column-default,service}.ts
#include "app/project_schema.hpp"
#include "app/auth_code.hpp"
#include "app/command_util.hpp"
#include "app/input_uuid.hpp"
#include "app/service_connect.hpp"
#include "app/signup_fields.hpp"
#include "core/time.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"
#include <charconv>
#include <optional>
#include <regex>

namespace cr::app {
namespace {
using lapilli::text::js_length;
void require(bool valid, const std::string &message) {
	if (!valid)
		throw AppError(400, message);
}
std::string lower(std::string s) {
	for (auto &c : s)
		if (c >= 'A' && c <= 'Z')
			c = static_cast<char>(c - 'A' + 'a');
	return s;
}
std::string literal(const std::string &s) {
	std::string out = "E'";
	for (char c : s) {
		if (c == '\\' || c == '\'')
			out += c;
		out += c;
	}
	return out + "'";
}
} // namespace
std::string column_default(const std::string &value, const std::string &type) {
	require(value.find('\0') == std::string::npos && js_length(value) <= 16384, "Invalid default value");
	auto t = lapilli::text::js_trim(value);
	if (type == "integer" || type == "bigint") {
		std::string_view v = t;
		if (v.starts_with('-') || v.starts_with('+'))
			v.remove_prefix(1);
		require(!v.empty() && v.find_first_not_of("0123456789") == v.npos, "Default must be an integer literal");
		std::int64_t n = 0;
		auto result = std::from_chars(t.data() + (t.starts_with('+') ? 1 : 0), t.data() + t.size(), n);
		require(result.ec == std::errc{} && (type == "bigint" || (n >= INT32_MIN && n <= INT32_MAX)),
		        "Integer default is out of range");
		return std::to_string(n);
	}
	if (type == "boolean") {
		t = lower(t);
		require(t == "true" || t == "false", "Default must be true or false");
		return t;
	}
	if (type == "json") {
		require(Json::accept(value), "Default must be valid JSON");
		return literal(value) + "::jsonb";
	}
	if (type == "uuid") {
		static const std::regex uuid("[0-9a-fA-F]{8}(-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}");
		require(t.size() == 36 && std::regex_match(t, uuid), "Default must be a UUID literal");
		return literal(t) + "::uuid";
	}
	if (type == "timestamp") {
		static const std::regex timestamp(
		    R"([0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(\.[0-9]{1,6})?(Z|[+-]([01][0-9]|2[0-3]):[0-5][0-9]))");
		require(t.size() <= 32 && std::regex_match(t, timestamp) && core::parse_iso8601(t.substr(0, 19) + "Z"),
		        "Default must be an ISO timestamp with timezone");
		return literal(t) + "::timestamptz";
	}
	require(type == "text", "Unsupported default type");
	return literal(value);
}
namespace {
const char *const admin_fields[] = {"data_sharing",      "identity_claims", "service_scopes",
                                    "profile_access",    "onsite_mfa",      "consent_mode",
                                    "composite_origins", "hub_url",         "service_operations",
                                    "session_operations",
                                    "connected_host",    "operator_tenant"};
const Json &get(const Json &j, std::string_view key) {
	static const Json nil = nullptr;
	auto it = j.find(std::string(key));
	return it == j.end() ? nil : *it;
}
Json pick(const Json &from, std::initializer_list<const char *> keys) {
	Json result = Json::object();
	for (auto key : keys)
		if (from.contains(key))
			result[key] = from.at(key);
	return result;
}
void valid(bool ok, const std::string &where) { require(ok, "Invalid definition: " + where); }
std::string str(const Json &j, const std::string &key) {
	auto &v = get(j, key);
	valid(v.is_string(), key + ": expected string");
	return v.get<std::string>();
}
void strings(const Json &list, const std::string &where, size_t max = SIZE_MAX) {
	valid(list.is_array() && list.size() <= max, where);
	for (auto &v : list)
		valid(v.is_string(), where);
}
void check_admin(Json &d, const Json &columns) {
	if (d.contains("data_sharing")) {
		auto &shares = d.at("data_sharing");
		valid(shares.is_array(), "data_sharing");
		PermissionKeys seen;
		for (auto &s : shares) {
			s = pick(s, {"project_key", "access", "description", "modules", "columns"});
			auto target = str(s, "project_key");
			valid(!target.empty() && seen.insert(target).second, "duplicate data_sharing project: " + target);
			if (!s.contains("access"))
				s["access"] = "read";
			valid(s.at("access") == "read" || s.at("access") == "readwrite", "access");
			if (s.contains("description"))
				str(s, "description");
			if (s.contains("modules"))
				strings(s.at("modules"), "modules");
			if (s.contains("columns")) {
				strings(s.at("columns"), "columns");
				PermissionKeys names;
				for (auto &c : s.at("columns")) {
					auto k = c.get<std::string>();
					valid(names.insert(k).second, "duplicate shared column: " + k);
					valid(columns.contains(k) && get(columns.at(k), "_deleted") != true,
					      "shared column is not active in user_data: " + k);
				}
			}
		}
	}
	if (d.contains("identity_claims")) {
		strings(d.at("identity_claims"), "identity_claims");
		for (auto &v : d.at("identity_claims"))
			valid(v == "discord_id" || v == "discord_username", "identity_claims");
	}
	if (d.contains("service_scopes")) {
		static const std::regex pattern("[a-z][a-z0-9-]*:[a-z][a-z0-9-]*");
		strings(d.at("service_scopes"), "service_scopes");
		for (auto &v : d.at("service_scopes")) {
			auto &s = v.get_ref<const std::string &>();
			valid(s.size() <= 64 && std::regex_match(s, pattern),
			      "service scope must be '<resource>:<action>' in lowercase");
		}
	}
	if (d.contains("profile_access")) {
		auto &p = d.at("profile_access");
		valid(p.is_object() && p.size() == 3, "profile_access");
		if (get(p, "users") != "all") {
			strings(get(p, "users"), "users", 10000);
			for (auto &v : p.at("users")) {
				auto id = lower(v.get<std::string>());
				valid(is_input_uuid(id), "users");
				v = id;
			}
		}
		for (auto op : {"read", "write"}) {
			PermissionKeys allowed = {"displayName", "avatarUrl", "bio", "roleTitle", "expertise", "hobbies"};
			if (std::string_view(op) == "read")
				allowed.insert({"login", "email", "role"});
			strings(get(p, op), op, allowed.size());
			for (auto &v : p.at(op))
				valid(allowed.contains(v.get<std::string>()), op);
		}
	}
	if (d.contains("onsite_mfa")) {
		auto &p = d.at("onsite_mfa");
		valid(p.is_object() && get(p, "required").is_boolean() &&
		          (get(p, "min_assurance") == "high" || get(p, "min_assurance") == "medium") &&
		          p.size() == (p.contains("allowed_place_ids") ? 3U : 2U),
		      "onsite_mfa");
		if (p.contains("allowed_place_ids")) {
			static const std::regex id("[A-Za-z0-9._:-]+");
			auto &ids = p.at("allowed_place_ids");
			strings(ids, "allowed_place_ids");
			valid(!ids.empty(), "allowed_place_ids");
			for (auto &v : ids) {
				auto &s = v.get_ref<const std::string &>();
				valid(s.size() <= 128 && std::regex_match(s, id), "allowed_place_ids");
			}
		}
	}
	if (d.contains("service_operations")) {
		auto &ops = d.at("service_operations");
		valid(ops.is_array() && ops.size() <= 500, "service_operations");
		PermissionKeys actions;
		for (auto &op : ops) {
			static const std::regex pattern("[a-zA-Z][a-zA-Z0-9_.:-]{1,127}");
			auto a = str(op, "action"), risk = str(op, "risk");
			valid(a.size() <= 128 && std::regex_match(a, pattern) && actions.insert(a).second &&
			          op.size() == (op.contains("upload") ? 4U : 3U),
			      "service_operations.action");
			valid(risk == "read" || risk == "sensitive_read" || risk == "important", "risk");
			auto &permissions = get(op, "permissions");
			strings(permissions, "permissions", 64);
			bool extra = false;
			for (auto &v : permissions) {
				auto n = js_length(v.get_ref<const std::string &>());
				valid(n > 0 && n <= 200, "permissions");
				extra |= v != "identity.basic";
			}
			valid(!permissions.empty() && (risk == "read" || extra),
			      "Protected operations require an explicit permission beyond identity.basic");
			if (op.contains("upload")) {
				const auto &u = op.at("upload"), &b = get(u, "maximumBytes"), &t = get(u, "timeoutSeconds");
				valid(risk == "important" && u.size() == 2 && b.is_number_integer() && b >= 1 && b <= 2147483648LL &&
				          t.is_number_integer() && t >= 1 && t <= 300,
				      "upload");
			}
		}
	}
	if (d.contains("session_operations")) {
		strings(d.at("session_operations"), "session_operations", 500);
		PermissionKeys seen;
		for (auto &name : d.at("session_operations"))
			valid(seen.insert(name.get<std::string>()).second, "session_operations");
	}
	if (d.contains("consent_mode")) {
		auto mode = str(d, "consent_mode");
		valid(mode == "off" || mode == "warn" || mode == "enforce", "consent_mode");
	}
	if (d.contains("operator_tenant")) {
		const auto tenant = str(d, "operator_tenant");
		valid(tenant == "personal" || is_uuid(tenant), "operator_tenant");
	}
	if (d.contains("connected_host"))
		valid(connect::is_domain(str(d, "connected_host")), "connected_host");
	if (d.contains("composite_origins"))
		strings(d.at("composite_origins"), "composite_origins", 100);
}
struct Column {
	std::string name, type, suffix;
	bool nullable;
	std::string ddl(bool create) const {
		return "\"" + name + "\" " + type + (create && !nullable ? " NOT NULL" : "") + suffix;
	}
};
std::vector<Column> parse_columns(Json &d) {
	std::vector<Column> result;
	if (!d.contains("user_data"))
		return result;
	auto &data = d.at("user_data");
	data = pick(data, {"columns"});
	valid(get(data, "columns").is_object(), "user_data.columns");
	static const std::map<std::string, std::string> types = {
	    {"text", "text"},  {"integer", "int4"}, {"bigint", "int8"}, {"boolean", "bool"}, {"timestamp", "timestamptz"},
	    {"json", "jsonb"}, {"uuid", "uuid"}};
	static const std::regex name("[a-zA-Z_][a-zA-Z0-9_]*");
	static const PermissionKeys reserved = {
	    "select", "insert", "update", "delete", "drop",   "alter",   "create",     "table",      "from",
	    "where",  "user",   "users",  "grant",  "revoke", "user_id", "created_at", "updated_at", "_deleted_columns"};
	for (auto &[k, c] : data.at("columns").items()) {
		valid(k.size() <= 63 && std::regex_match(k, name) && !reserved.contains(lower(k)), "invalid column identifier");
		c = pick(c, {"type", "module", "nullable", "description", "default_value", "_deleted"});
		auto type = str(c, "type");
		auto path = "user_data.columns." + k + ".";
		valid(types.contains(type), path + "type");
		valid(!str(c, "module").empty(), path + "module: module is required");
		if (c.contains("description"))
			str(c, "description");
		if (!c.contains("nullable"))
			c["nullable"] = true;
		valid(c.at("nullable").is_boolean() && (!c.contains("_deleted") || c.at("_deleted").is_boolean()),
		      path + "expected boolean");
		std::string suffix;
		if (c.contains("default_value")) {
			auto v = str(c, "default_value");
			try {
				suffix = " DEFAULT " + column_default(v, type);
			} catch (const AppError &e) {
				throw AppError(400, "Invalid definition: " + path + "default_value: " + e.what());
			}
		}
		if (get(c, "_deleted") != true)
			result.push_back({k, types.at(type), suffix, c.at("nullable").get<bool>()});
	}
	return result;
}
Json migrate(io::Database &tx, const std::string &slug, const std::vector<Column> &columns) {
	auto table = project_table(slug);
	auto create =
	    "CREATE TABLE IF NOT EXISTS " + table + " (user_id UUID NOT NULL REFERENCES users(id) ON DELETE CASCADE";
	for (auto &c : columns)
		create += ", " + c.ddl(true);
	tx.query(create + ", _deleted_columns JSONB NOT NULL DEFAULT '{}', created_at TIMESTAMPTZ NOT NULL DEFAULT now(), "
	                  "updated_at TIMESTAMPTZ NOT NULL DEFAULT now(), PRIMARY KEY(user_id))");
	auto existing = tx.query("SELECT attname,typname FROM pg_attribute a JOIN pg_type t ON t.oid=a.atttypid WHERE "
	                         "attrelid=$1::regclass AND attnum>0 AND NOT attisdropped",
	                         {table});
	std::map<std::string, std::string> types;
	for (auto &r : existing.rows)
		types[*r[0]] = *r[1];
	Json added = Json::array();
	for (auto &c : columns) {
		if (types.contains(c.name)) {
			require(types.at(c.name) == c.type, "Column type change is not supported: " + c.name);
			continue;
		}
		tx.query("ALTER TABLE " + table + " ADD COLUMN IF NOT EXISTS " + c.ddl(false));
		added.push_back(c.name);
	}
	return added;
}
void invalidate(io::Redis &redis, const std::string &key) {
	std::string cursor = "0";
	do {
		auto page = redis.command({"SCAN", cursor, "MATCH", "project_data:*:" + key, "COUNT", "200"});
		cursor = page.elements.at(0).str;
		std::vector<std::string> keys;
		for (auto &k : page.elements.at(1).elements)
			keys.push_back(k.str);
		if (!keys.empty())
			redis.del(keys);
	} while (cursor != "0");
}
// Allocate once, accounting for truncated keys, collisions and orphaned relations.
std::string allocate_slug(io::Database &tx, const std::string &key) {
	auto base = lower(key.substr(0, 50));
	std::replace(base.begin(), base.end(), '-', '_');
	for (int n = 1; n < 1000; ++n) {
		auto suffix = n == 1 ? std::string{} : "_" + std::to_string(n);
		auto slug = base.substr(0, 50 - suffix.size()) + suffix;
		if (tx.query("SELECT 1 WHERE EXISTS(SELECT 1 FROM managed_projects WHERE storage_slug=$1) OR to_regclass($2) "
		             "IS NOT NULL",
		             {slug, project_table(slug)})
		        .empty())
			return slug;
	}
	throw AppError(409, "Project storage is unavailable");
}
} // namespace
Json update_schema(io::Database &db, io::Redis &redis, const Config &config, const std::string &key, Json payload,
                   const SchemaChange &change) {
	const auto &admin = change.admin;
	const bool create = change.create, by_admin = change.trusted_operator || !admin.empty();
	bool reactivated = false;
	std::optional<ProjectCredentials> issued;
	Json registration;
	Json ignored = Json::array(), added;
	valid(payload.is_object(), "(root)");
	if (by_admin && !change.service_connect && payload.contains("connected_host"))
		throw AppError(403, "Service connection must use the registration flow");
	if (!by_admin) {
		if (cmd::js_truthy(get(payload, "key")) && payload.at("key") != key)
			throw AppError(400, "project key mismatch");
		for (auto field : admin_fields)
			if (payload.erase(field))
				ignored.push_back(field);
		if (!get(payload, "project").is_object())
			payload["project"] = Json::object();
		payload["project"]["key"] = key;
	}
	db.transaction([&](io::Database &tx) {
		if (create) {
			if (!change.trusted_operator && (admin.empty() || !is_effective_admin(tx, admin)))
				throw AppError(403, "System admin required");
			static const std::regex allowed("[a-zA-Z][a-zA-Z0-9_-]{1,62}");
			valid(key.size() <= 63 && std::regex_match(key, allowed), "project.key");
			auto &meta = get(payload, "project");
			valid(!str(meta, "name").empty(), "project.name: name is required");
			if (meta.contains("description"))
				str(meta, "description");
			// Serialize slug allocation with other registrars.
			tx.query("LOCK TABLE managed_projects IN SHARE ROW EXCLUSIVE MODE");
			const auto reserved = tx.query("SELECT cr_concordia_reserved_key($1)", {key});
			if (!change.service_connect && reserved.rows.at(0).at(0) == "t")
				throw AppError(403, "Service connection must use the registration flow");
			const auto initial_schema = change.service_connect
			    ? pick(payload, {"connected_host", "operator_tenant"}).dump() : "{}";
			auto previous = tx.query("SELECT is_active, schema_definition ? 'connected_host' AS connected "
			                         "FROM managed_projects WHERE key=$1 FOR UPDATE", {key});
			if (!previous.empty()) {
				if (previous.rows.front()[0] == "t")
					throw AppError(409, "Project '" + key + "' already exists");
				if (!change.service_connect && previous.at(0, "connected") == "t")
					throw AppError(403, "Service connection must use the registration flow");
				// The definition is replaced as a whole; credentials and stored columns stay as they were.
				tx.query("UPDATE managed_projects SET is_active=true,description='',schema_definition=$2::jsonb WHERE key=$1", {key, initial_schema});
				reactivated = true;
				registration = Json{{"message", "Project reactivated"}, {"key", key}};
			} else {
				auto slug = allocate_slug(tx, key);
				issued = ProjectCredentials{key, "proj_" + key + "_" + random_uuid().substr(0, 8), random_uuid()};
				tx.query("INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition) "
				         "VALUES($1,$2,$3,$4,$5,$6::jsonb)",
				         {key, slug, str(meta, "name"), issued->client_id, core::bcrypt::hash(issued->client_secret, 12), initial_schema});
				registration = Json{{"message", "Project registered"}, {"key", key},
				                    {"name", str(meta, "name")},       {"clientId", issued->client_id},
				                    {"clientSecret", issued->client_secret}, {"tableCreated", false}};
			}
		}
		auto row = tx.query(
		    "SELECT name,description,storage_slug,schema_definition FROM managed_projects WHERE key=$1 FOR UPDATE",
		    {key});
		if (row.empty())
			throw AppError(404, "Project not found");
		auto old = cmd::parse_jsonb(row.rows[0][3]);
		Json d = pick(payload, {"endpoint", "user_data", "consent", "signup_fields"});
		valid(!payload.contains("project") || payload.at("project").is_object(), "project");
		auto meta = pick(get(payload, "project"), {"key", "name", "description"});
		if (!meta.contains("key"))
			meta["key"] = key;
		static const std::regex allowed("[a-zA-Z][a-zA-Z0-9_-]{1,62}");
		valid(str(meta, "key").size() <= 63 && std::regex_match(str(meta, "key"), allowed), "project.key");
		require(meta.at("key") == key, "Project key in body does not match request key");
		if (!meta.contains("name"))
			meta["name"] = *row.rows[0][0];
		valid(!str(meta, "name").empty(), "project.name: name is required");
		if (!meta.contains("description"))
			meta["description"] = row.rows[0][1].value_or("");
		if (str(meta, "description").empty() && get(get(old, "project"), "description").is_string())
			meta["description"] = old.at("project").at("description");
		d["project"] = meta;
		if (d.contains("endpoint")) {
			auto &e = d.at("endpoint");
			e = pick(e, {"url", "frontend_url", "same_server", "bridge_path"});
			for (const std::string name : {"url", "frontend_url"}) {
				if (name != "url" && !e.contains(name))
					continue;
				e[name] = lapilli::text::js_trim(str(e, name));
				valid(lapilli::url::parse(str(e, name)).has_value(), "endpoint." + name);
			}
			if (e.contains("bridge_path"))
				str(e, "bridge_path");
			if (!e.contains("same_server"))
				e["same_server"] = false;
			valid(e.at("same_server").is_boolean(), "endpoint.same_server");
		}
		auto columns = parse_columns(d);
		for (auto field : admin_fields)
			if (payload.contains(field))
				d[field] = payload.at(field);
		check_admin(d, get(get(d, "user_data"), "columns"));
		auto preserve = [&](const char *field) {
			if (!d.contains(field) && old.contains(field))
				d[field] = old.at(field);
		};
		for (auto field : admin_fields)
			preserve(field);
		for (auto field : {"endpoint", "consent", "signup_fields"})
			preserve(field);
		for (auto &origin : get(d, "composite_origins"))
			require(
			    is_composite_origin(origin, key, config.is_development),
			    "composite_origins must contain canonical HTTPS origins (development exceptions require cernere-test)");
		if (d.contains("hub_url"))
			require(is_composite_origin(d.at("hub_url"), key, config.is_development),
			        "hub_url must be a canonical HTTPS origin");
		// Either list may come from the stored definition, so compare them once both are in place.
		for (auto &name : get(d, "session_operations")) {
			auto &ops = get(d, "service_operations");
			valid(std::ranges::any_of(ops, [&](const Json &op) { return get(op, "action") == name && !op.contains("upload"); }),
			      "session_operations must name declared service_operations without upload");
		}
		if (d.contains("consent")) {
			auto errors = consent_declaration_errors(d, get(old, "consent"));
			std::string msg;
			for (auto &error : errors)
				msg += (msg.empty() ? "" : "; ") + error;
			require(errors.empty(), "Invalid consent declaration: " + msg);
			if (payload.contains("consent"))
				for (auto &permission : d.at("consent").at("permissions"))
					permission["purpose"] = lapilli::text::js_trim(str(permission, "purpose"));
		}
		if (payload.contains("signup_fields"))
			signup::check_submission(tx, key, d, old);
		added = migrate(tx, *row.rows[0][2], columns);
		const auto &old_columns = get(get(old, "user_data"), "columns");
		for (auto &[name, c] : old_columns.items()) {
			if (!get(get(d, "user_data"), "columns").contains(name)) {
				d["user_data"]["columns"][name] = c;
				d["user_data"]["columns"][name]["_deleted"] = true;
			}
		}
		auto data = d.dump();
		tx.query("UPDATE managed_projects SET name=$2,description=$3,schema_definition=$4::jsonb,updated_at=now() "
		         "WHERE key=$1",
		         {key, str(meta, "name"), str(meta, "description"), data});
		tx.query(
		    "INSERT INTO project_definition_history(project_key,definition,version,applied_by) SELECT "
		    "$1,$2::jsonb,coalesce(max(version),0)+1,$3::uuid FROM project_definition_history WHERE project_key=$1",
		    {key, data, admin.empty() ? io::PgValue() : io::PgValue(admin)});
		// Deliver last, while the row is still uncommitted: a refused delivery leaves no project behind.
		if (issued && change.deliver)
			change.deliver(*issued);
	});
	if (!create || reactivated)
		invalidate(redis, key);
	if (create) {
		registration["columnsAdded"] = added;
		return registration;
	}
	Json response = {{"message", "Schema updated"}, {"key", key}, {"columnsAdded", added}};
	if (!ignored.empty())
		response["adminOwnedFieldsPreserved"] = ignored;
	return response;
}
Json rotate_project_secret(io::Database &db, const std::string &key, const DeliverCredentials &deliver) {
	ProjectCredentials issued{key, {}, random_uuid()};
	const auto digest = core::bcrypt::hash(issued.client_secret, 12);
	db.transaction([&](io::Database &tx) {
		const auto row = tx.query(
		    "UPDATE managed_projects SET client_secret_hash=$2,credential_generation=credential_generation+1,updated_at=now() "
		    "WHERE key=$1 RETURNING client_id",
		    {key, digest});
		if (row.empty())
			throw AppError(404, "Project not found");
		issued.client_id = *row.rows[0][0];
		if (deliver)
			deliver(issued);
	});
	return Json{{"message", "Project secret rotated"},
	            {"key", key},
	            {"clientId", issued.client_id},
	            {"clientSecret", issued.client_secret}};
}
} // namespace cr::app

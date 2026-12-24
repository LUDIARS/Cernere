// Domain: signup-fields
// @spec サービス経由ログイン時の「そのサービスで使うデータ」入力 設計 / 3. 判定 (Cernere 側)
#include "app/signup_fields.hpp"
#include "app/auth_http.hpp"
#include "app/command_util.hpp"
#include "app/federation.hpp"
#include "app/project_dispatch.hpp"
#include "app/sharing.hpp"
#include "core/integer.hpp"
#include "core/jwt.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"
#include <algorithm>
#include <charconv>
#include <regex>

namespace cr::app::signup {
namespace {
using lapilli::text::js_length;
using lapilli::text::js_trim;
const Json &get(const Json &p, std::string_view key) {
	static const Json empty = nullptr;
	auto i = p.find(std::string(key));
	return i == p.end() ? empty : *i;
}
std::string str(const Json &p, const std::string &key) {
	auto &v = get(p, key);
	return v.is_string() ? v.get<std::string>() : "";
}
bool has(const Json &a, const Json &k) { return a.is_array() && std::ranges::find(a, k) != a.end(); }
bool option(const Json &f, const Json &value) {
	for (auto &o : get(f, "options"))
		if (get(o, "value") == value)
			return true;
	return false;
}
bool active(const Json &f, const Json &values) {
	auto &when = get(f, "visibleWhen");
	return when.is_null() || get(values, str(when, "column")) == when.at("value");
}
[[noreturn]] void invalid() { throw AppError(501, "This sign-up field declaration is not supported"); }
void check(bool ok) {
	if (!ok)
		invalid();
}
void string_limit(const Json &s, std::size_t limit, bool empty = false) {
	check(s.is_string() && (empty || s != "") && js_length(s.get_ref<const std::string &>()) <= limit);
}
std::string identifier(const std::string &k) {
	static const std::regex safe("[a-zA-Z][a-zA-Z0-9_:]{0,62}");
	check(k.size() <= 63 && std::regex_match(k, safe) && k != "user_id" && k != "updated_at" && k != "created_at");
	return "\"" + k + "\"";
}
} // namespace
Json declaration(const Json &raw) {
	const auto &version = get(raw, "version");
	check(raw.is_object() && raw.size() == 2 && core::jwt::is_js_safe_integer(version) && version >= 1 &&
	      version <= 1000000);
	Json fields = get(raw, "fields");
	check(fields.is_array() && fields.size() <= 20);
	static const PermissionKeys keys{"project",     "column", "label",   "required",     "input",  "max_length",
	                                 "placeholder", "help",   "options", "visible_when", "minimum"};
	static const PermissionKeys types{"text", "textarea", "select", "tabs", "boolean", "number"};
	PermissionKeys names;
	for (auto &f : fields) {
		check(f.is_object());
		for (auto &entry : f.items())
			check(keys.contains(entry.key()));
		auto k = str(f, "column"), input = str(f, "input");
		identifier(k);
		check(names.insert(k).second && types.contains(input));
		if (f.contains("project"))
			string_limit(f.at("project"), 128);
		f["label"] = js_trim(str(f, "label"));
		string_limit(f.at("label"), 40);
		if (!f.contains("required"))
			f["required"] = false;
		check(f.at("required").is_boolean());
		if (f.contains("help"))
			string_limit(f.at("help"), 400, true);
		if (f.contains("placeholder"))
			string_limit(f.at("placeholder"), 200, true);
		if (f.contains("max_length")) {
			auto &limit = f.at("max_length");
			check((input == "text" || input == "textarea") && core::jwt::is_js_safe_integer(limit) && limit >= 1 &&
			      limit <= 2000);
		}
		if (f.contains("minimum"))
			check(input == "number" && core::jwt::is_js_safe_integer(f.at("minimum")));
		check(f.contains("options") == (input == "tabs" || input == "select"));
		if (f.contains("options")) {
			auto &opts = f.at("options");
			check(opts.is_array() && !opts.empty() && opts.size() <= 50);
			PermissionKeys values;
			for (auto &o : opts) {
				check(o.is_object() && o.size() == 2);
				string_limit(get(o, "value"), 100);
				check(values.insert(str(o, "value")).second);
				o["label"] = js_trim(str(o, "label"));
				string_limit(o.at("label"), 100);
			}
		}
		if (f.contains("visible_when")) {
			auto &cond = f.at("visible_when");
			check(cond.is_object() && cond.size() == 2);
			string_limit(get(cond, "column"), 128);
			string_limit(get(cond, "value"), 100);
		}
	}
	return fields;
}
Json Form::describe(bool review) const {
	if (version.is_null())
		return nullptr;
	return Json{{"version", version}, {"fields", review ? all : asked}};
}
void evaluate(Form &form, const Json &values, const Json &seen_version) {
	bool conditional = false;
	form.asked = Json::array();
	form.missing = Json::array();
	form.optional = Json::array();
	for (auto &f : form.all) {
		auto k = str(f, "column");
		auto &value = get(values, k);
		bool filled = !value.is_null() && (!value.is_string() || !js_trim(value.get<std::string>()).empty());
		f["value"] = filled ? value : Json(nullptr);
		f["filled"] = filled;
		conditional |= f.contains("visibleWhen");
		if (!active(f, values))
			continue;
		if (f.at("required") == true) {
			if (filled && (!f.at("options").is_array() || option(f, value)) &&
			    (!f.contains("minimum") || (value.is_number() && value >= f.at("minimum"))))
				continue;
			form.missing.push_back(k);
		} else {
			if (filled || (!seen_version.is_null() && (seen_version >= form.version || has(form.seen, k))))
				continue;
			form.optional.push_back(k);
		}
		form.asked.push_back(f);
	}
	if (conditional && !form.asked.empty())
		form.asked = form.all;
}
namespace {
Json normalize(const Json &f, const Json &raw, std::string &error) {
	auto input = str(f, "input");
	if (raw.is_null())
		return nullptr;
	if (input == "boolean") {
		if (!raw.is_boolean())
			error = "はい / いいえで選んでください";
		return raw;
	}
	if (input == "number") {
		std::int64_t n = 0;
		if (raw.is_string()) {
			auto s = js_trim(raw.get<std::string>());
			if (s.empty())
				return nullptr;
			auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
			if (ec != std::errc{} || end != s.data() + s.size() || !core::jwt::is_js_safe_integer(Json(n)))
				error = "整数で入力してください";
		} else if (core::jwt::is_js_safe_integer(raw))
			n = raw.get<std::int64_t>();
		else
			error = "整数で入力してください";
		if (!error.empty())
			return nullptr;
		if (f.contains("minimum") && n < f.at("minimum"))
			error = std::to_string(f.at("minimum").get<std::int64_t>()) + " 以上で入力してください";
		else if (f.at("columnType") == "integer" && (n > INT32_MAX || n < INT32_MIN))
			error = "大きすぎる数です";
		return n;
	}
	if (!raw.is_string()) {
		error = "文字で入力してください";
		return nullptr;
	}
	if (input == "select" || input == "tabs") {
		if (raw == "")
			return nullptr;
		if (!option(f, raw))
			error = "選択肢から選んでください";
		return raw;
	}
	auto s = js_trim(raw.get<std::string>());
	if (s.empty())
		return nullptr;
	auto limit = f.at("maxLength").get<std::size_t>();
	if (js_length(s) > limit)
		error = std::to_string(limit) + " 文字以内で入力してください";
	return s;
}
} // namespace
Json validate(const Json &fields, const Json &input) {
	Json current = Json::object(), errors = Json::object(), values = Json::object();
	for (auto &f : fields)
		current[str(f, "column")] = f.at("value");
	if (input.is_object())
		current.update(input);
	for (auto &f : fields) {
		if (!active(f, current))
			continue;
		auto k = str(f, "column");
		bool required = f.at("required") == true;
		if (!input.contains(k) && !required)
			continue;
		std::string error;
		auto value = normalize(f, current.at(k), error);
		if (!error.empty())
			errors[k] = error;
		else if (value.is_null() && required)
			errors[k] = "入力してください";
		else if (input.contains(k))
			values[k] = value;
	}
	if (!errors.empty())
		return Json{{"ok", false}, {"errors", errors}};
	return Json{{"ok", true}, {"values", values}};
}
namespace {
std::optional<std::string> http_origin(const std::string &url) {
	auto u = lapilli::url::parse(url);
	if (!u || (u->protocol != "https:" && u->protocol != "http:") || !u->username.empty() || !u->password.empty())
		return std::nullopt;
	return u->origin();
}
} // namespace
std::optional<std::string> return_origin(const std::string &path) {
	if (!path.starts_with("/") || path.starts_with("//") || path.starts_with("/\\") || js_length(path) > 4096)
		return std::nullopt;
	auto u = lapilli::url::parse("https://cernere.internal")->resolve(path);
	if (!u || u->origin() != "https://cernere.internal")
		return std::nullopt;
	auto q = lapilli::url::parse_query(u->search);
	auto target = u->pathname == "/composite/login" ? lapilli::url::query_get(q, "origin").value_or("") : "";
	if (target.empty())
		target = lapilli::url::query_get(q, "redirect_uri").value_or("");
	return http_origin(target);
}
namespace {
struct Source {
	Json definition;
	std::string table;
	const Json &columns() const { return get(get(definition, "user_data"), "columns"); }
	const Json &shares() const { return get(definition, "data_sharing"); }
	bool writable(const std::string &caller, const std::string &k) const {
		if (shares().is_array())
			for (auto &entry : shares())
				if (str(entry, "project_key") == caller && get(entry, "access") == "readwrite")
					return share_permits(entry, columns().at(k), k);
		return false;
	}
};
Json other_services(io::Database &db, const Source &src, const std::string &caller, const std::string &k,
                    std::map<std::string, std::string> &names) {
	Json out = Json::array();
	for (auto &entry : src.shares()) {
		auto other = str(entry, "project_key");
		if (other.empty() || other == caller || !share_permits(entry, src.columns().at(k), k))
			continue;
		if (!names.contains(other)) {
			auto r = db.query("SELECT name FROM managed_projects WHERE key=$1", {other});
			names[other] = r.empty() ? other : *r.rows[0][0];
		}
		out.push_back(names.at(other));
	}
	return out;
}
Json view(const Json &f, const std::string &type) {
	auto input = str(f, "input");
	bool number = input == "number", boolean = input == "boolean";
	check(number ? (type == "integer" || type == "bigint") : boolean ? type == "boolean" : type == "text");
	Json v{{"project", nullptr}, {"column", f.at("column")}, {"label", f.at("label")}, {"required", f.at("required")}};
	// Assemble the view in Node's field order, independent of jsonb object order.
	if (f.contains("visible_when")) {
		const auto &when = f.at("visible_when");
		v["visibleWhen"] = Json{{"column", when.at("column")}, {"value", when.at("value")}};
	}
	if (f.contains("minimum"))
		v["minimum"] = f.at("minimum");
	v["input"] = input;
	v["columnType"] = type;
	v["maxLength"] = nullptr;
	if (input == "text" || input == "textarea")
		v["maxLength"] = f.value("max_length", input == "text" ? 200 : 2000);
	for (auto k : {"placeholder", "help"})
		v[k] = get(f, k);
	v["options"] = nullptr;
	for (auto &o : get(f, "options"))
		v["options"].push_back(Json{{"value", o.at("value")}, {"label", o.at("label")}});
	v["visibleTo"] = nullptr;
	v["sharedWith"] = nullptr;
	return v;
}
} // namespace
// Validate only a newly submitted declaration. Stored fields can outlive retired columns.
void check_submission(io::Database &db, const std::string &own, Json &definition, const Json &old) {
	auto &raw = definition.at("signup_fields");
	Json fields;
	try {
		fields = declaration(raw);
	} catch (const AppError &) {
		throw AppError(400, "Invalid signup_fields declaration: signup_fields.(root): invalid declaration");
	}
	std::map<std::string, Source> sources{{own, {definition, {}}}};
	std::map<std::string, std::string> modules;
	std::vector<std::string> errors;
	std::size_t index = 0;
	for (const auto &f : fields) {
		auto where = "signup_fields.fields." + std::to_string(index++) + ".";
		auto key = f.value("project", own), k = str(f, "column"), input = str(f, "input");
		if (!sources.contains(key)) {
			auto row =
			    db.query("SELECT schema_definition FROM managed_projects WHERE key=$1 AND is_active FOR SHARE", {key});
			if (row.empty()) {
				errors.push_back(where + "project: " + key + " is not an active project");
				continue;
			}
			sources[key] = {cmd::parse_jsonb(row.rows[0][0]), {}};
		}
		auto &src = sources.at(key);
		auto &col = get(src.columns(), k);
		if (!col.is_object() || cmd::js_truthy(get(col, "_deleted"))) {
			errors.push_back(where + "column: " + k + " is not an active user_data column" +
			                 (key == own ? "" : " of " + key));
			continue;
		}
		if (key != own && !src.writable(own, k)) {
			bool grant = false;
			for (auto &s : src.shares())
				if (str(s, "project_key") == own && get(s, "access") == "readwrite")
					grant = true;
			errors.push_back(where +
			                 (grant ? "column: " + k + " of " + key + " is outside the data_sharing grant for " + own
			                        : "project: " + key + " has no readwrite data_sharing grant for " + own));
			continue;
		}
		auto type = str(col, "type"), module = str(col, "module");
		modules[k] = module;
		if (!(input == "number" ? (type == "integer" || type == "bigint")
		                        : type == (input == "boolean" ? "boolean" : "text")))
			errors.push_back(where + "input: " + input + " does not fit column type " + type);
		if (key == own && f.at("required") == true)
			for (auto &p : get(get(definition, "consent"), "permissions"))
				if (str(p, "key") == "user_data.module:" + module && get(p, "level") == "recommended")
					errors.push_back(where + "required: " + k + " belongs to recommended module " + module +
					                 " and cannot be required");
	}
	index = 0;
	for (auto &f : fields) {
		auto where = "signup_fields.fields." + std::to_string(index++) + ".";
		if (!f.contains("visible_when"))
			continue;
		auto &cond = f.at("visible_when");
		auto k = str(f, "column"), selector = str(cond, "column");
		bool ok = false;
		for (auto &s : fields)
			if (str(s, "column") == selector && !s.contains("visible_when") && s.at("required") == true &&
			    (s.at("input") == "tabs" || s.at("input") == "select") && option(s, cond.at("value")) &&
			    s.value("project", own) == f.value("project", own) && modules.contains(k) &&
			    modules.contains(selector) && modules.at(k) == modules.at(selector))
				ok = true;
		if (!ok)
			errors.push_back(where +
			                 "visible_when: requires an unconditional required selector in the same source and module");
	}
	auto &prev = get(get(old, "signup_fields"), "version");
	if (prev.is_number() && raw.at("version") < prev)
		errors.push_back("signup_fields.version: must not go down (stored " + prev.dump() + ", got " +
		                 raw.at("version").dump() + ")");
	if (!errors.empty()) {
		std::string msg;
		for (auto &e : errors)
			msg += (msg.empty() ? "" : "; ") + e;
		throw AppError(400, "Invalid signup_fields declaration: " + msg);
	}
	raw["fields"] = fields;
}
Form load(io::Database &db, const std::string &user, const std::string &project, const std::string &slug,
          const Json &definition, const Json &grants, const Json &denials) {
	Form form;
	auto &raw = get(definition, "signup_fields");
	if (raw.is_null())
		return form;
	auto fields = declaration(raw);
	form.project = project;
	form.version = raw.at("version");
	form.tables[project] = project_table(slug);
	auto record = db.query("SELECT fields_version,fields_seen FROM user_service_consents WHERE user_id=$1 AND "
	                       "subject_kind='project' AND subject_key=$2 AND revoked_at IS NULL FOR UPDATE",
	                       {user, project});
	Json seen_version = nullptr;
	if (!record.empty() && record.rows[0][0]) {
		seen_version = core::require_integer<int>(*record.rows[0][0]);
		auto seen = cmd::parse_jsonb(record.rows[0][1]);
		if (seen.is_array())
			for (auto &k : seen)
				if (k.is_string() && !has(form.seen, k))
					form.seen.push_back(k);
	}
	auto denied = denied_permission_keys(db, user, project);
	for (auto &v : grants)
		denied.erase(v.get<std::string>());
	for (auto &v : denials)
		denied.insert(v.get<std::string>());
	std::map<std::string, Source> sources{{project, {definition, form.tables.at(project)}}};
	std::map<std::string, std::string> names;
	std::map<std::string, std::vector<std::string>> reads;
	std::map<std::string, std::string> modules;
	for (auto &f : fields) {
		auto key = f.value("project", project), k = str(f, "column");
		bool shared = key != project;
		if (!sources.contains(key)) {
			auto row = db.query(
			    "SELECT schema_definition,storage_slug FROM managed_projects WHERE key=$1 AND is_active FOR SHARE",
			    {key});
			if (row.empty())
				continue;
			sources[key] = {cmd::parse_jsonb(row.rows[0][0]), project_table(*row.rows[0][1])};
		}
		auto &src = sources.at(key);
		auto &col = get(src.columns(), k);
		if (!col.is_object() || cmd::js_truthy(get(col, "_deleted")) || (shared && !src.writable(project, k)))
			continue;
		auto module = str(col, "module"), permission = "user_data.module:" + module;
		if (!shared && !module.empty() && denied.contains(permission))
			continue;
		Json v = view(f, str(col, "type"));
		if (shared) {
			v["project"] = key;
			v["sharedWith"] = other_services(db, src, project, k, names);
		} else if (!module.empty()) {
			for (auto &p : get(get(definition, "consent"), "permissions"))
				if (str(p, "key") == permission) {
					check(f.at("required") != true || get(p, "level") != "recommended");
					v["visibleTo"] = get(p, "visible_to");
					break;
				}
		}
		modules[k] = module;
		form.tables[key] = src.table;
		form.all.push_back(v);
		reads[key].push_back(k);
	}
	// Conditional selectors must not depend on another project's data or on a hidden module.
	for (auto &f : form.all)
		if (f.contains("visibleWhen")) {
			auto &when = f.at("visibleWhen");
			auto selector =
			    std::ranges::find_if(form.all, [&](const Json &v) { return v.at("column") == when.at("column"); });
			check(selector != form.all.end() && selector->at("required") == true &&
			      !selector->contains("visibleWhen") && option(*selector, when.at("value")) &&
			      selector->at("project") == f.at("project") &&
			      modules.at(str(*selector, "column")) == modules.at(str(f, "column")));
		}
	Json values = Json::object();
	for (auto &[key, cols] : reads) {
		std::string projection;
		for (auto &k : cols) {
			if (!projection.empty())
				projection += ",";
			auto col = identifier(k);
			if (str(sources.at(key).columns().at(k), "type") == "bigint")
				col += "::text";
			projection += "to_jsonb(" + col + ")";
		}
		auto row =
		    db.query("SELECT " + projection + " FROM " + form.tables.at(key) + " WHERE user_id=$1 FOR UPDATE", {user});
		if (!row.empty())
			for (std::size_t i = 0; i < cols.size(); ++i)
				values[cols[i]] = cmd::parse_jsonb(row.rows[0][i]);
	}
	evaluate(form, values, seen_version);
	return form;
}
void write(io::Database &db, io::Redis &redis, const std::string &user, const Form &form, const Json &values,
           bool save_seen) {
	std::map<std::string, std::vector<std::string>> groups;
	groups[form.project] = {};
	Json seen = form.seen;
	for (auto &v : form.all) {
		auto k = str(v, "column");
		if (!has(seen, k))
			seen.push_back(k);
		if (values.contains(k))
			groups[v.at("project").is_null() ? form.project : str(v, "project")].push_back(k);
	}
	for (auto &[key, keys] : groups) {
		io::PgParams params{user};
		std::string columns = "user_id", args = "$1", updates;
		for (auto &k : keys) {
			auto col = identifier(k);
			auto &v = values.at(k);
			if (v.is_null())
				params.emplace_back(std::nullopt);
			else
				params.emplace_back(v.is_string() ? v.get<std::string>() : v.dump());
			columns += "," + col;
			args += ",$" + std::to_string(params.size());
			updates += col + "=EXCLUDED." + col + ",";
		}
		auto conflict = keys.empty() ? "NOTHING" : "UPDATE SET " + updates + "updated_at=now()";
		db.query("INSERT INTO " + form.tables.at(key) + "(" + columns + ") VALUES(" + args +
		             ") ON CONFLICT(user_id) DO " + conflict,
		         params);
	}
	if (save_seen)
		db.query("UPDATE user_service_consents SET fields_version=$3, fields_seen=$4 WHERE user_id=$1 AND "
		         "subject_kind='project' AND subject_key=$2",
		         {user, form.project, form.version.dump(), seen.dump()});
	for (auto &entry : form.tables)
		redis.del({"project_data:" + user + ":" + entry.first});
}
namespace {
std::string project_for_return(io::Database &db, const Json &input) {
	auto path = str(input, "returnTo");
	if (!input.is_object() || input.size() != 1 || !get(input, "returnTo").is_string() || js_length(path) > 4096)
		throw AppError(400, "returnTo is required");
	auto origin = return_origin(path);
	if (!origin)
		return "";
	auto rows = db.query("SELECT key,schema_definition#>>'{endpoint,frontend_url}' FROM managed_projects WHERE "
	                     "is_active ORDER BY key COLLATE \"C\"");
	for (auto &r : rows.rows)
		if (r[1] && http_origin(*r[1]) == origin)
			return *r[0];
	return "";
}
Json command(CommandContext &ctx, const Json &input, bool save) {
	auto key = str(input, "projectKey");
	if (save) {
		bool valid = input.is_object() && input.size() == 2 && !key.empty() && js_length(key) <= 128 &&
		             get(input, "fields").is_object();
		if (valid)
			for (auto &e : input.at("fields").items())
				if (js_length(e.key()) > 128)
					valid = false;
		if (!valid)
			throw AppError(400, "projectKey and fields are required");
	}
	Json result;
	std::string user;
	ctx.db.transaction([&](io::Database &db) {
		if (!save)
			key = project_for_return(db, input);
		if (key.empty())
			return;
		auto rows = db.query(
		    "SELECT name,storage_slug,schema_definition FROM managed_projects WHERE is_active AND key=$1 FOR SHARE",
		    {key});
		if (rows.empty() || get(cmd::parse_jsonb(rows.rows[0][2]), "signup_fields").is_null()) {
			if (save)
				throw AppError(404, "This service does not ask for sign-up fields");
			return;
		}
		auto &r = rows.rows[0];
		auto def = cmd::parse_jsonb(r[2]);
		if (!save && http_origin(str(get(def, "endpoint"), "frontend_url")) != return_origin(str(input, "returnTo")))
			return;
		user = resolve_service_subject(db, ctx.user_id).subject;
		auto form = load(db, user, key, *r[1], def);
		if (save) {
			auto checked = validate(form.asked, input.at("fields"));
			if (checked.at("ok") == false) {
				result = Json{{"ok", false}, {"fieldErrors", checked.at("errors")}};
				return;
			}
			write(db, ctx.sessions.redis(), user, form, checked.at("values"), false);
			form = load(db, user, key, *r[1], def);
		}
		result = form.describe(false);
		result["projectKey"] = key;
		result["serviceName"] = *r[0];
		result["missingRequired"] = form.missing;
		if (save)
			result["ok"] = true;
	});
	if (save && get(result, "ok") == true)
		log_auth_event("signup_fields.saved", Json{{"userId", user}, {"projectKey", key}});
	return result;
}
} // namespace
void register_commands(Dispatcher &d) {
	d.declare_module("signup_fields", "Unknown signup_fields action", true);
	d.add("signup_fields", "for_return", [](CommandContext &c, const Json &p) { return command(c, p, false); });
	d.add("signup_fields", "save", [](CommandContext &c, const Json &p) { return command(c, p, true); });
}
} // namespace cr::app::signup

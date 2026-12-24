// Domain: authorization
// @spec サービス初回ログイン時の権限確認 (同意) 設計 / 4. 判定の関門
#include "app/consent.hpp"
#include "app/command_util.hpp"
#include "lapilli/text.hpp"
#include <algorithm>
#include <regex>

namespace cr::app {
namespace {
constexpr std::string_view module_prefix = "user_data.module:";
const Json &field(const Json &obj, const char *key) {
	static const Json empty = nullptr;
	auto it = obj.find(key);
	return it == obj.end() ? empty : *it;
}
std::string text(const Json &obj, const char *key) {
	const auto &v = field(obj, key);
	return v.is_string() ? v.get<std::string>() : "";
}
bool bounded(const Json &v, int max) { return v.is_number_integer() && v >= 1 && v <= max; }
PermissionKeys strings(const Json &array) {
	PermissionKeys keys;
	if (array.is_array())
		for (auto &v : array)
			if (v.is_string())
				keys.insert(v.get<std::string>());
	return keys;
}
bool valid_declaration(const Json &d) {
	auto &ps = field(d, "permissions");
	if (!d.is_object() || d.size() != 2 || !bounded(field(d, "version"), 1000000) || !ps.is_array() || ps.size() > 100)
		return false;
	static const std::regex pattern(R"([a-z_]+\.[A-Za-z0-9_:.-]+)");
	for (auto &p : ps) {
		auto key = text(p, "key"), level = text(p, "level"), purpose = lapilli::text::js_trim(text(p, "purpose"));
		auto &visibility = field(p, "visible_to");
		if (!p.is_object() || p.size() != 4 || key.size() > 160 || !std::regex_match(key, pattern) ||
		    (level != "required" && level != "recommended") || purpose.empty() ||
		    lapilli::text::to_utf16(purpose).size() > 400 || !visibility.is_array() || visibility.empty() ||
		    visibility.size() > 3)
			return false;
		for (auto &v : visibility)
			if (v != "self" && v != "service_users" && v != "public")
				return false;
	}
	return true;
}
// service-operation-policy.ts: a malformed list confers no operation capabilities.
std::vector<std::string> operations(const Json &policies, bool *valid = nullptr) {
	if (!policies.is_array() || policies.size() > 500)
		return {};
	static const std::regex name("[a-zA-Z][a-zA-Z0-9_.:-]{1,127}");
	PermissionKeys actions, seen;
	std::vector<std::string> out;
	for (auto &p : policies) {
		auto action = text(p, "action"), risk = text(p, "risk");
		auto &keys = field(p, "permissions");
		if (!p.is_object() || p.size() != (p.contains("upload") ? 4u : 3u) || action.size() > 128 ||
		    !std::regex_match(action, name) || !actions.insert(action).second ||
		    (risk != "read" && risk != "sensitive_read" && risk != "important") || !keys.is_array() || keys.empty() ||
		    keys.size() > 64)
			return {};
		if (p.contains("upload")) {
			auto &u = p.at("upload");
			if (risk != "important" || u.size() != 2 || !bounded(field(u, "timeoutSeconds"), 300) ||
			    !field(u, "maximumBytes").is_number_integer() || field(u, "maximumBytes") < 1 ||
			    field(u, "maximumBytes") > 2147483648LL)
				return {};
		}
		bool explicit_key = false;
		for (auto &v : keys) {
			if (!v.is_string())
				return {};
			auto k = v.get<std::string>();
			if (k.empty() || lapilli::text::to_utf16(k).size() > 200)
				return {};
			if (k != "identity.basic")
				explicit_key = true;
			if (k.starts_with("service_operation.") && std::regex_match(k.substr(18), name) && seen.insert(k).second)
				out.push_back(k);
		}
		if (risk != "read" && !explicit_key)
			return {};
	}
	if (valid) *valid = true;
	return out;
}
// capsFromOidcScopes: an OIDC client is limited to its registered scopes, never to a project definition.
std::vector<std::string> oidc_caps(const std::vector<std::string> &scopes) {
	std::vector<std::string> out;
	for (const auto &scope : scopes)
		if (scope == "email" || scope == "profile")
			out.push_back("oidc." + scope);
	return out;
}
std::vector<std::string> caps(const Json &d, const OidcScopes &scopes) {
	if (scopes)
		return oidc_caps(*scopes);
	static const PermissionKeys profile{"login", "displayName", "email",     "avatarUrl", "role",
	                                    "bio",   "roleTitle",   "expertise", "hobbies"};
	std::vector<std::string> out;
	PermissionKeys seen, modules;
	for (auto mode : {"read", "write"}) {
		auto &list = field(field(d, "profile_access"), mode);
		if (list.is_array())
			for (auto &v : list)
				if (v.is_string()) {
					auto f = v.get<std::string>();
					if (profile.contains(f) && seen.insert(f).second)
						out.push_back("profile." + f);
				}
	}
	auto &claims = field(d, "identity_claims");
	if (claims.is_array())
		for (auto &v : claims)
			if (v == "discord_id" || v == "discord_username")
				out.push_back("identity_claim." + v.get<std::string>());
	for (auto &col : field(field(d, "user_data"), "columns"))
		if (field(col, "_deleted") != true && field(col, "module").is_string())
			modules.insert("user_data.module:" + text(col, "module"));
	out.insert(out.end(), modules.begin(), modules.end());
	for (auto &key : operations(field(d, "service_operations")))
		out.push_back(key);
	return out;
}
struct Permission {
	std::string key;
	bool required;
	Json purpose;
};
std::vector<Permission> effective(const Json &d, bool declared, const OidcScopes &scopes) {
	auto keys = caps(d, scopes);
	std::vector<Permission> out{{"identity.basic", true, nullptr}};
	if (!declared) {
		for (auto &k : keys)
			out.push_back({k, false, nullptr});
		return out;
	}
	PermissionKeys allowed(keys.begin(), keys.end());
	static const std::regex module("[A-Za-z0-9_-]{1,64}");
	for (const auto &p : d.at("consent").at("permissions")) {
		auto k = text(p, "key");
		Permission entry{k, field(p, "level") == "required", lapilli::text::js_trim(text(p, "purpose"))};
		if (k == "identity.basic") {
			out.front() = entry;
			continue;
		}
		if (!allowed.contains(k))
			continue;
		if (k.starts_with(module_prefix) && !std::regex_match(k.substr(module_prefix.size()), module))
			continue;
		out.push_back(entry);
	}
	std::stable_partition(out.begin(), out.end(), [](auto &p) { return p.required; });
	return out;
}
} // namespace
Json require_service_operation_policy(const Json &definition, const std::string &action) {
	bool valid = false;
	const auto &policies = field(definition, "service_operations");
	operations(policies, &valid);
	if (valid)
		for (auto &policy : policies)
			if (policy.at("action") == action) return policy;
	throw AppError(403, "Service operation is not classified");
}
PermissionKeys denied_permission_keys(io::Database &db, const std::string &user, const std::string &service) {
	auto rows =
	    db.query("SELECT category_key FROM user_data_optouts WHERE user_id=$1 AND service_id=$2", {user, service});
	PermissionKeys out;
	for (auto &row : rows.rows) {
		auto &k = *row[0];
		if (k.starts_with("consent:") && k.size() > 8)
			out.insert(k.substr(8));
		else if (k.starts_with("module:"))
			out.insert("user_data." + k);
	}
	return out;
}
Json project_permissions(const Json &definition, const PermissionKeys &granted, const PermissionKeys &denied,
                         const PermissionKeys &optouts) {
	bool declared = valid_declaration(field(definition, "consent"));
	auto permissions = effective(definition, declared, std::nullopt);
	// A recommended permission needs an explicit decision. A required one needs a grant.
	bool satisfied = std::ranges::all_of(
	    permissions, [&](const auto &p) { return granted.contains(p.key) || (!p.required && denied.contains(p.key)); });
	Json result = Json::array(), modules = Json::array();
	for (auto &p : permissions) {
		bool blocked = optouts.contains(p.key);
		bool allowed = satisfied && !blocked && (!declared || granted.contains(p.key));
		result.push_back(Json{{"key", p.key},
		                      {"allowed", allowed},
		                      {"state", blocked   ? "denied"
		                                : allowed ? "granted"
		                                          : "undecided"},
		                      {"purpose", p.purpose}});
	}
	for (auto &k : optouts)
		if (k.starts_with(module_prefix))
			modules.push_back(k.substr(module_prefix.size()));
	return Json{{"permissions", result}, {"optedOutModules", modules}};
}
Json get_user_permissions(io::Database &db, const std::string &project, const std::string &user) {
	auto rows = db.query("SELECT p.schema_definition,c.granted,c.denied FROM managed_projects p LEFT JOIN "
	                     "user_service_consents c ON c.subject_key=p.key AND c.subject_kind='project' AND c.user_id=$2 "
	                     "AND c.revoked_at IS NULL WHERE p.key=$1 AND p.is_active",
	                     {project, user});
	if (rows.empty())
		throw AppError(404, "Project not found");
	auto &row = rows.rows.front();
	return project_permissions(cmd::parse_jsonb(row[0]), strings(cmd::parse_jsonb(row[1])),
	                           strings(cmd::parse_jsonb(row[2])), denied_permission_keys(db, user, project));
}
// Declaration updates are distinct from reading an existing declaration: narrowing caps
// must hide obsolete entries without making a stored declaration disappear.
std::vector<std::string> consent_declaration_errors(const Json &d, const Json &previous, const OidcScopes &scopes) {
	auto &raw = field(d, "consent");
	if (!valid_declaration(raw))
		return {"consent.(root): invalid consent declaration"};
	auto allowed = caps(d, scopes);
	PermissionKeys seen;
	std::vector<std::string> errors;
	auto signature = [](const Json &v) {
		PermissionKeys result;
		for (auto &p : v.at("permissions"))
			result.insert(text(p, "key") + "=" + text(p, "level"));
		return result;
	};
	static const std::regex known(
	    R"((identity\.basic|profile\.(login|displayName|email|avatarUrl|role|bio|roleTitle|expertise|hobbies)|identity_claim\.(discord_id|discord_username)|user_data\.module:[A-Za-z0-9_-]{1,64}|oidc\.(profile|email)|service_operation\.[A-Za-z][A-Za-z0-9_.:-]{1,127}))");
	int i = 0;
	for (auto &p : raw.at("permissions")) {
		auto where = "consent.permissions." + std::to_string(i++);
		auto key = text(p, "key");
		if (!seen.insert(key).second)
			errors.push_back(where + ".key: duplicate permission " + key);
		if (!std::regex_match(key, known))
			errors.push_back(where + ".key: unknown permission " + key);
		else if (key == "identity.basic") {
			if (p.at("level") != "required")
				errors.push_back(where + ".level: identity.basic is always required");
		} else if (std::ranges::find(allowed, key) == allowed.end())
			errors.push_back(where + ".key: " + key + " is outside the administrator grant");
	}
	if (valid_declaration(previous)) {
		auto &v = raw.at("version"), &old = previous.at("version");
		if (v < old)
			errors.push_back("consent.version: must not go down (stored " + old.dump() + ", got " + v.dump() + ")");
		if (v == old && signature(raw) != signature(previous))
			errors.emplace_back("consent.version: raise the version when permissions or levels change");
	}
	return errors;
}
Json consent_requirement(const Json &def, const Json &granted, const Json &denied, const Json &sharing,
                         const OidcScopes &scopes) {
	bool declared = valid_declaration(field(def, "consent"));
	bool active = granted.is_array();
	auto yes = strings(granted), no = strings(denied);
	Json required = Json::array(), recommended = Json::array(), missing = Json::array(), pending = Json::array();
	static const PermissionKeys personality{"profile.bio", "profile.roleTitle", "profile.expertise", "profile.hobbies"};
	for (auto &p : effective(def, declared, scopes)) {
		auto &key = p.key;
		bool known = yes.contains(key) || no.contains(key);
		Json visibility = Json::array();
		bool shared = false;
		if (declared)
			for (auto &entry : def.at("consent").at("permissions"))
				if (entry.at("key") == key) {
					for (auto &v : entry.at("visible_to")) {
						visibility.push_back(Json{{"audience", v}, {"source", "service"}});
						shared |= v != "self";
					}
					break;
				}
		if (key.starts_with(module_prefix)) {
			Json services = Json::array();
			for (auto &share : sharing) {
				auto &modules = field(share, "modules");
				if (!modules.is_array() || modules.empty() ||
				    strings(modules).contains(key.substr(module_prefix.size())))
					services.push_back(share.at("name"));
			}
			if (!services.empty()) {
				shared = true;
				visibility.push_back(
				    Json{{"audience", "other_services"}, {"source", "cernere"}, {"services", services}});
			}
		}
		if (p.required && !yes.contains(key))
			missing.push_back(key);
		if (!p.required && !known)
			pending.push_back(key);
		Json decision = nullptr;
		if (known)
			decision = yes.contains(key) ? "granted" : "denied";
		(p.required ? required : recommended)
		    .push_back(Json{{"key", key},
		                    {"kind", key.substr(0, key.find('.'))},
		                    {"level", p.required ? "required" : "recommended"},
		                    {"purpose", p.purpose},
		                    {"visibleTo", visibility},
		                    {"sharedBeyondSelf", shared},
		                    {"privacyDependent", personality.contains(key)},
		                    {"isNew", active && !known},
		                    {"decision", decision}});
	}
	bool satisfied = missing.empty() && pending.empty();
	Json view{{"version", declared ? def.at("consent").at("version") : Json(0)},
	          {"declared", declared},
	          {"reconsent", active && !satisfied},
	          {"required", required},
	          {"recommended", recommended}};
	return Json{
	    {"view", view}, {"satisfied", satisfied}, {"missingRequired", missing}, {"pendingRecommended", pending}};
}
std::string consent_gate_action(std::string_view mode, bool satisfied, bool mandatory, bool missing_fields) {
	if (missing_fields || (mandatory && !satisfied))
		return "block";
	if (satisfied || mode == "off")
		return "pass";
	return mode == "warn" ? "warn" : "block";
}
} // namespace cr::app

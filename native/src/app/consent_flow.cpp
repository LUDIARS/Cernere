// Domain: authorization
// @spec サービス初回ログイン時の権限確認 (同意) 設計 / 4. 判定の関門 / 4.2 経路ごとの扱い
#include "app/consent_flow.hpp"
#include "app/auth_code.hpp"
#include "app/command_util.hpp"
#include "app/consent.hpp"
#include "app/federation.hpp"
#include "app/project_dispatch.hpp"
#include "app/signup_fields.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"
#include <algorithm>
#include <regex>

namespace cr::app {
namespace {
using namespace lapilli::crypto;
const Json &get(const Json &p, const char *k) {
	static const Json empty = nullptr;
	auto i = p.find(k);
	return i == p.end() ? empty : *i;
}
std::string str(const Json &p, const char *k) {
	auto &v = get(p, k);
	return v.is_string() ? v.get<std::string>() : "";
}
// The consent subject: a managed project, or an OIDC client (kind "oidc_client", key = client_id).
struct Project {
	std::string kind = "project";
	std::string key, slug, client, mode;
	Json definition, requirement, description, previous;
	signup::Form form;
	// user_data_optouts.service_id. The prefix keeps client ids apart from project keys.
	std::string service() const { return kind == "project" ? key : "oidc:" + key; }
};
[[noreturn]] void unsupported() { throw AppError(501, "This consent flow is not available in this server build"); }
struct Stored {
	Json yes = nullptr, no = nullptr, decided = nullptr, revoked = nullptr;
};
// Reads and locks the user's decision. `previous` keeps the grants of a revoked decision too.
Stored stored_decision(io::Database &db, const std::string &user, Project &p) {
	Stored out;
	auto rows = db.query("SELECT granted,denied," + cmd::iso("decided_at") + "," + cmd::iso("revoked_at") +
	                         " FROM user_service_consents WHERE user_id=$1 AND subject_kind=$2 AND subject_key=$3 FOR UPDATE",
	                     {user, p.kind, p.key});
	if (rows.empty())
		return out;
	auto &r = rows.rows.front();
	out.decided = cmd::nullable(r[2]);
	out.revoked = cmd::nullable(r[3]);
	p.previous = cmd::parse_jsonb(r[0]);
	if (!r[3]) {
		out.yes = p.previous;
		out.no = cmd::parse_jsonb(r[1]);
	}
	return out;
}
void describe(Project &p, const std::string &name, const Stored &decision, bool ticket) {
	p.description = Json{{"serviceName", name},
	                     {"subjectKind", p.kind},
	                     {"view", p.requirement.at("view")},
	                     {"satisfied", p.requirement.at("satisfied")},
	                     {"signupFields", p.form.describe(!ticket)}};
	if (!ticket) {
		p.description["mode"] = p.mode;
		p.description["subjectKey"] = p.key;
		p.description["decidedAt"] = decision.decided;
		p.description["revokedAt"] = decision.revoked;
	}
}
std::string consent_mode(const std::string &mode) { return mode == "warn" || mode == "enforce" ? mode : "off"; }
// resolveOidcSubject. No row (unknown or inactive client) is nullopt. An empty user means nobody signed in yet.
std::optional<Project> resolve_client(io::Database &db, const std::string &user, const std::string &client) {
	auto rows = db.query("SELECT name,consent_mode,consent,scopes FROM oidc_clients WHERE client_id=$1 AND is_active FOR SHARE",
	                     {client});
	if (rows.empty())
		return std::nullopt;
	auto &row = rows.rows.front();
	Project p;
	p.kind = "oidc_client";
	p.key = client;
	p.mode = consent_mode(row[1].value_or(""));
	p.definition = Json{{"consent", cmd::parse_jsonb(row[2])}};
	std::vector<std::string> scopes;
	for (auto &scope : cmd::parse_jsonb(row[3]))
		if (scope.is_string())
			scopes.push_back(scope.get<std::string>());
	const auto decision = user.empty() ? Stored{} : stored_decision(db, user, p);
	p.requirement = consent_requirement(p.definition, decision.yes, decision.no, Json::array(), scopes);
	describe(p, *row[0], decision, false);
	return p;
}
Project resolve(io::Database &db, const std::string &user, const std::string &key, bool ticket = false) {
	auto rows = db.query("SELECT name,storage_slug,client_id,schema_definition FROM managed_projects WHERE key=$1 AND "
	                     "is_active FOR SHARE",
	                     {key});
	if (rows.empty()) {
		if (ticket)
			throw AppError(404, "The service is no longer available", "consent_subject_gone");
		throw AppError(404, "Service not found or inactive");
	}
	auto &row = rows.rows.front();
	Project p;
	p.key = key;
	p.slug = row[1].value_or("");
	p.client = row[2].value_or("");
	p.definition = cmd::parse_jsonb(row[3]);

	p.mode = consent_mode(str(p.definition, "consent_mode"));
	Json sharing = Json::array();
	for (auto &share : get(p.definition, "data_sharing")) {
		auto target = str(share, "project_key");
		if (target.empty())
			continue;
		auto names = db.query("SELECT name FROM managed_projects WHERE key=$1", {target});
		sharing.push_back(
		    Json{{"name", names.empty() ? target : *names.rows.front()[0]}, {"modules", get(share, "modules")}});
	}
	const auto decision = stored_decision(db, user, p);
	p.requirement = consent_requirement(p.definition, decision.yes, decision.no, sharing);
	p.form = signup::load(db, user, key, p.slug, p.definition);
	describe(p, *row[0], decision, ticket);
	return p;
}
// Keep the opt-out, column backup, OAuth deletion and decision in one transaction.
Json remove_module_data(io::Database &db, const Project &p, const std::string &user, const std::string &module) {
	static const std::regex safe("[a-zA-Z][a-zA-Z0-9_:]{0,62}");
	Json deleted = Json::array();
	std::string sets, backup = "coalesce(_deleted_columns,'{}'::jsonb)";
	for (auto &[k, v] : get(get(p.definition, "user_data"), "columns").items()) {
		if (str(v, "module") != module || cmd::js_truthy(get(v, "_deleted")))
			continue;
		if (!std::regex_match(k, safe) || k == "user_id" || k == "created_at" || k == "updated_at")
			unsupported();
		auto col = "\"" + k + "\"";
		deleted.push_back(k);
		sets += col + "=NULL,";
		backup +=
		    " || CASE WHEN " + col + " IS NULL THEN '{}'::jsonb ELSE jsonb_build_object('" + k + "'," + col + ") END";
	}
	if (!sets.empty())
		db.query("UPDATE " + project_table(p.slug) + " SET " + sets + "_deleted_columns=" + backup +
		             ",updated_at=now() WHERE user_id=$1",
		         {user});
	db.query("DELETE FROM project_oauth_tokens WHERE user_id=$1 AND project_key=$2", {user, p.key});
	return deleted;
}
Json module_optouts(CommandContext &ctx, const Json &params, const std::string &op) {
	auto key = cmd::require_str(params, "projectKey");
	auto user = require_service_access(ctx.db, ctx.user_id).subject;
	if (op == "list_optouts") {
		auto rows = ctx.db.query("SELECT category_key," + cmd::iso("opted_out_at") +
		                             " FROM user_data_optouts WHERE user_id=$1 AND service_id=$2",
		                         {user, key});
		Json result = Json::array();
		for (auto &r : rows.rows)
			result.push_back(Json{{"userId", user}, {"serviceId", key}, {"categoryKey", *r[0]}, {"optedOutAt", *r[1]}});
		return result;
	}
	auto module = cmd::require_str(params, "moduleKey"), category = "module:" + module;
	Json result = {{"projectKey", key}, {"moduleKey", module}};
	ctx.db.transaction([&](io::Database &tx) {
		auto rows =
		    tx.query("SELECT storage_slug,schema_definition FROM managed_projects WHERE key=$1 FOR UPDATE", {key});
		if (op == "remove_optout") {
			tx.query("DELETE FROM user_data_optouts WHERE user_id=$1 AND service_id=$2 AND category_key=$3",
			         {user, key, category});
			result["message"] = "Opt-out removed";
		} else {
			tx.query("INSERT INTO user_data_optouts(user_id,service_id,category_key) VALUES($1,$2,$3) ON CONFLICT DO "
			         "NOTHING",
			         {user, key, category});
			if (rows.empty()) {
				result["message"] = "Opted out (no project)";
			} else {
				Project project;
				project.key = key;
				project.slug = rows.rows.front()[0].value_or("");
				project.definition = cmd::parse_jsonb(rows.rows.front()[1]);
				result["message"] = "Opted out";
				result["deletedColumns"] = remove_module_data(tx, project, user, module);
			}
		}
		ctx.sessions.redis().del({"project_data:" + user + ":" + key});
	});
	return result;
}
struct Decision {
	Json yes = Json::array(), no = Json::array(), values, errors;
	signup::Form form;
};
Decision prepare(io::Database &db, const Project &p, const std::string &user, const std::string &action,
                 const Json &input) {
	Decision decision;
	if (action == "deny") {
		decision.no = p.requirement.at("missingRequired");
		return decision;
	}
	const auto &recommended = get(input, "recommended");
	for (auto level : {"required", "recommended"})
		for (auto &v : p.requirement.at("view").at(level)) {
			auto &k = v.at("key");
			bool allow = action != "revoke" &&
			             (v.at("level") == "required" || std::ranges::find(recommended, k) != recommended.end());
			(allow ? decision.yes : decision.no).push_back(k);
		}
	// The submitted decision can both hide and re-enable a module. Validate against that
	// effective set before consuming a ticket or writing any part of the decision.
	if (!p.form.version.is_null() && (action == "grant" || (action == "decide" && input.contains("fields")))) {
		auto &form = decision.form;
		form = signup::load(db, user, p.key, p.slug, p.definition, decision.yes, decision.no);
		auto checked = signup::validate(action == "grant" ? form.asked : form.all, get(input, "fields"));
		if (checked.at("ok") == false)
			decision.errors = checked.at("errors");
		else
			decision.values = checked.at("values");
	}
	return decision;
}
void save(io::Database &db, io::Redis &redis, const Project &p, const std::string &user, const std::string &action,
          const Decision &decision) {
	auto version = p.requirement.at("view").at("version").dump();
	auto &yes = decision.yes, &no = decision.no;
	bool revoke = action == "revoke", deny = action == "deny";
	if (!deny) {
		if (revoke) {
			if (p.previous.is_null())
				throw AppError(404, "No consent to revoke for this service");
			db.query("UPDATE user_service_consents SET revoked_at=now() WHERE user_id=$1 AND subject_kind=$3 "
			         "AND subject_key=$2",
			         {user, p.key, p.kind});
		} else {
			db.query("INSERT INTO "
			         "user_service_consents(user_id,subject_kind,subject_key,declaration_version,granted,denied) "
			         "VALUES($1,$6,$2,$3,$4,$5) "
			         "ON CONFLICT(user_id,subject_kind,subject_key) DO UPDATE SET "
			         "declaration_version=excluded.declaration_version,granted=excluded.granted,denied=excluded.denied,"
			         "decided_at=now(),revoked_at=NULL",
			         {user, p.key, version, yes.dump(), no.dump(), p.kind});
		}
		auto current = denied_permission_keys(db, user, p.service());
		constexpr std::string_view prefix = "user_data.module:";
		for (auto &keys : {&yes, &no})
			for (auto &item : *keys) {
				auto k = item.get<std::string>();
				bool reject = keys == &no;
				if (k == "identity.basic" || current.contains(k) == reject)
					continue;
				bool module = k.starts_with(prefix);
				auto category = module ? k.substr(std::string_view("user_data.").size()) : "consent:" + k;
				if (reject) {
					db.query("INSERT INTO user_data_optouts(user_id,service_id,category_key) VALUES($1,$2,$3) ON "
					         "CONFLICT DO NOTHING",
					         {user, p.service(), category});
					if (module)
						remove_module_data(db, p, user, k.substr(prefix.size()));
				} else
					db.query("DELETE FROM user_data_optouts WHERE user_id=$1 AND service_id=$2 AND category_key=$3",
					         {user, p.service(), category});
			}
		if (!decision.values.is_null())
			signup::write(db, redis, user, decision.form, decision.values, true);
		else if (p.kind == "project")
			redis.del({"project_data:" + user + ":" + p.key});
	}
	db.query(
	    "INSERT INTO consent_decisions(id,user_id,subject_kind,subject_key,declaration_version,action,granted,denied) "
	    "VALUES($1,$2,$8,$3,$4,$5,$6,$7)",
	    {random_uuid(), user, p.key, version,
	     deny || revoke         ? action
	     : p.previous.is_null() ? "grant"
	                            : "update",
	     yes.dump(), revoke ? p.previous.dump() : no.dump(), p.kind});
}
bool choices(const Json &p, bool ticket) {
	for (auto &[k, v] : p.items()) {
		if (k == "recommended") {
			if (!v.is_array() || v.size() > 100)
				return false;
			for (auto &s : v)
				if (!s.is_string() || lapilli::text::to_utf16(s.get<std::string>()).size() > 160)
					return false;
		} else if (k == "fields") {
			if (!v.is_object())
				return false;
			for (auto &entry : v.items())
				if (lapilli::text::to_utf16(entry.key()).size() > 128)
					return false;
		} else if (ticket ? (k != "ticket" && k != "decision") : (k != "subjectKind" && k != "subjectKey"))
			return false;
	}
	return ticket || p.contains("recommended");
}
Json command(CommandContext &ctx, const Json &input, const std::string &action) {
	Json result;
	bool saved_fields = false;
	std::string user;
	ctx.db.transaction([&](io::Database &db) {
		user = resolve_service_subject(db, ctx.user_id).subject;
		if (action == "list") {
			result = Json::array();
			auto records =
			    db.query("SELECT c.subject_kind,c.subject_key FROM user_service_consents c LEFT JOIN managed_projects "
			             "p ON p.key=c.subject_key WHERE c.user_id=$1 AND (c.subject_kind!='project' OR p.is_active)",
			             {user});
			for (auto &r : records.rows) {
				if (*r[0] == "project")
					result.push_back(resolve(db, user, *r[1]).description);
				else if (auto client = resolve_client(db, user, *r[1]))
					result.push_back(client->description);
			}
			return;
		}
		auto kind = str(input, "subjectKind"), key = str(input, "subjectKey");
		if ((kind != "project" && kind != "oidc_client") || key.empty() || lapilli::text::to_utf16(key).size() > 128 ||
		    (action == "decide" && !choices(input, false)))
			throw AppError(400, "subjectKind, subjectKey (and recommended) are required");
		auto load = [&] {
			if (kind == "project")
				return resolve(db, user, key);
			auto client = resolve_client(db, user, key);
			if (!client)
				throw AppError(404, "Service not found or inactive");
			return std::move(*client);
		};
		auto p = load();
		if (action != "get") {
			auto d = prepare(db, p, user, action, input);
			if (!d.errors.is_null()) {
				result = Json{{"fieldErrors", d.errors}};
				return;
			}
			save(db, ctx.sessions.redis(), p, user, action, d);
			saved_fields = !d.values.is_null();
			p = load();
		}
		result = p.description;
	});
	if (result.contains("fieldErrors"))
		return result;
	if (saved_fields)
		log_auth_event("signup_fields.saved", Json{{"userId", user}, {"projectKey", str(input, "subjectKey")}});
	if (action == "decide" || action == "revoke")
		log_auth_event("consent.decided", Json{{"userId", user},
		                                       {"projectKey", str(input, "subjectKey")},
		                                       {"decision", action == "decide" ? "update" : "revoke"}});
	return result;
}
std::string ticket_key(const std::string &id) { return "consent-ticket:" + base64url_encode(sha256_raw(id)); }
Json code_subject(io::Database &db, const Config &config, const Json &actor, const Json &binding, const Project &p) {
	auto user = str(actor, "userId");
	auto state = current_user_state(db, user);
	Json subject{
	    {"sub", user}, {"role", state.role}, {"mfaRevision", state.mfa_revision}, {"authEpoch", state.auth_epoch}};
	for (auto k : {"authEpoch", "authentication", "deviceId"})
		if (!get(actor, k).is_null())
			subject[k] = actor.at(k);
	if (!core::jwt::is_js_safe_integer(subject.at("authEpoch")))
		throw Revoked("User session was revoked");
	assert_user_session_current(db, config, subject, p.key);
	require_service_access(db, user);
	auto origin = str(binding, "origin");
	if (str(binding, "audience") != "service" || str(binding, "projectKey") != p.key ||
	    !is_pkce_s256_challenge(get(binding, "codeChallenge")) ||
	    !is_composite_origin(get(binding, "origin"), p.key, config.is_development) ||
	    project_composite_target(db, config, p.client, origin).key != p.key)
		throw AppError(401, "Invalid Composite destination");
	return subject;
}
// URLSearchParams.set
void put_query(lapilli::url::Url &url, const std::string &key, const std::string &value) {
	auto params = lapilli::url::parse_query(url.search);
	std::erase_if(params, [&](auto &item) { return item.first == key; });
	params.emplace_back(key, value);
	url.search = "?" + lapilli::url::serialize_query(params);
}
Json destination(const Json &cont, const Json &binding) {
	if (cont.is_null() || str(cont, "kind") == "none")
		return nullptr;
	auto origin = str(binding, "origin");
	bool post = str(cont, "kind") == "post_message";
	auto url = lapilli::url::parse(str(cont, post ? "origin" : "url"));
	if (!url || !url->username.empty() || !url->password.empty() || url->origin() != origin ||
	    (url->protocol != "https:" && url->protocol != "http:"))
		throw AppError(401, "Invalid Composite destination");
	static const std::regex shape("[A-Za-z0-9_-]{32,512}");
	const auto state = str(cont, "state");
	const bool stated = state.size() <= 512 && std::regex_match(state, shape);
	if (post) {
		Json out{{"kind", "post_message"}, {"origin", origin}};
		if (stated)
			out["state"] = state;
		return out;
	}
	if (str(cont, "kind") != "redirect")
		unsupported();
	// The service checks its state when the browser comes back, so it travels in the address from here on.
	if (stated)
		put_query(*url, "state", state);
	url->hash.clear();
	return Json{{"kind", "redirect"}, {"url", url->href()}};
}
Json complete(const Json &cont, bool deny, const std::string &code) {
	if (cont.is_null())
		return Json{{"kind", "none"}};
	if (cont.at("kind") == "post_message") {
		Json message{{"type", "cernere:auth"}};
		if (deny)
			message["error"] = "consent_denied";
		else if (!code.empty())
			message["authCode"] = code;
		if (cont.contains("state"))
			message["state"] = cont.at("state");
		return Json{{"kind", "post_message"}, {"origin", cont.at("origin")}, {"message", message}};
	}
	auto u = lapilli::url::parse(str(cont, "url"));
	if (!u)
		throw AppError(401, "Invalid Composite destination");
	if (deny || !code.empty()) {
		put_query(*u, deny ? "error" : "code", deny ? "consent_denied" : code);
	}
	return Json{{"kind", "redirect"}, {"url", u->href()}};
}
} // namespace
Json oidc_consent_info(io::Database &db, const std::string &client, const std::string &subject) {
	Json out = nullptr;
	db.transaction([&](io::Database &tx) {
		auto p = resolve_client(tx, subject, client);
		if (!p || p->mode == "off")
			return;
		out = Json{{"mode", p->mode},
		           {"satisfied", p->requirement.at("satisfied")},
		           {"view", p->requirement.at("view")}};
	});
	return out;
}
std::vector<std::string> settle_oidc_consent(io::Database &db, io::Redis &redis, const std::string &client,
                                             const std::string &subject, const std::vector<std::string> &scope,
                                             const std::optional<Json> &recommended) {
	std::string event;
	db.transaction([&](io::Database &tx) {
		auto p = resolve_client(tx, subject, client);
		if (!p || p->mode == "off")
			return;
		if (recommended) {
			save(tx, redis, *p, subject, "grant", prepare(tx, *p, subject, "grant", Json{{"recommended", *recommended}}));
			event = "consent.decided";
		} else if (p->requirement.at("satisfied") != true) {
			if (p->mode != "warn")
				throw AppError(403, "Consent to this application's permissions is required", "consent_required");
			event = "consent.would_block";
		}
	});
	if (!event.empty())
		log_auth_event(event, Json{{"userId", subject}, {"clientId", client}});
	return without_denied_scopes(db, client, subject, scope);
}
std::vector<std::string> without_denied_scopes(io::Database &db, const std::string &client, const std::string &subject,
                                               const std::vector<std::string> &scope) {
	const auto denied = denied_permission_keys(db, subject, "oidc:" + client);
	std::vector<std::string> out;
	for (const auto &item : scope)
		if (item == "openid" || !denied.contains("oidc." + item))
			out.push_back(item);
	return out;
}
void register_consent(Dispatcher &d) {
	for (std::string op : {"list_optouts", "optout", "remove_optout"})
		d.add("managed_project", op, [op](CommandContext &ctx, const Json &p) { return module_optouts(ctx, p, op); });
	d.declare_module("consent", "Unknown consent action", true);
	for (std::string op : {"list", "get", "decide", "revoke"})
		d.add("consent", op, [op](CommandContext &ctx, const Json &p) { return command(ctx, p, op); });
}
std::optional<Json> service_consent_gate(AuthDeps &deps, const Json &actor, const Json &binding,
                                         const std::string &channel, const Json &continuation, bool deliver) {
	if (channel != "service" && channel != "browser")
		unsupported();
	auto key = str(binding, "projectKey"), user = str(actor, "userId");
	Json record;
	bool missing = false;
	deps.db.transaction([&](io::Database &db) {
		auto p = resolve(db, resolve_service_subject(db, user).subject, key);
		auto subject = code_subject(db, deps.config, actor, binding, p);
		missing = !p.form.missing.empty();
		if (consent_gate_action(p.mode, p.requirement.at("satisfied").get<bool>(), true, missing) == "pass")
			return;
		Json auth = Json::object();
		for (auto field : {"userId", "displayName", "email", "role", "authentication", "deviceId"})
			if (actor.contains(field))
				auth[field] = field == std::string_view("email") ? Json(nullptr) : actor.at(field);
		auth["authEpoch"] = subject.at("authEpoch");
		auto cont = continuation;
		if (cont.is_null() && channel == "service")
			cont = Json{{"kind", "post_message"}, {"origin", binding.at("origin")}};
		record = Json{{"authUser", auth},
		              {"subject", Json{{"kind", "project"}, {"key", key}}},
		              {"channel", channel},
		              {"authCodeBinding", binding},
		              {"continuation", destination(cont, binding)},
		              {"declarationVersion", p.requirement.at("view").at("version")},
		              {"deliverAuthCode", deliver},
		              {"createdAt", core::now_ms()}};
	});
	if (record.is_null())
		return std::nullopt;
	auto id = base64url_encode(random_bytes(32));
	deps.sessions.redis().set_ex(ticket_key(id), record.dump(), 600);
	auto base = deps.config.frontend_url;
	while (!base.empty() && base.back() == '/')
		base.pop_back();
	log_auth_event(missing ? "signup_fields.required" : "consent.required",
	               Json{{"userId", user}, {"projectKey", key}});
	return Json{{"error", "consent_required"},
	            {"code", "consent_required"},
	            {"consentRequired", true},
	            {"consentUrl", base + "/consent?ticket=" + id}};
}
HttpReply consent_route(AuthDeps &deps, const std::string &action, const std::string &body, const std::string &header,
                        const AuthRequestCtx &ctx) {
	bool decide = action == "consent/decide";
	Json input;
	std::string id = body;
	if (decide) {
		auto parsed = lapilli::json::try_parse(body.empty() ? "{}" : body);
		if (!parsed)
			throw AppError(400, "Invalid JSON");
		input = *parsed;
		id = str(input, "ticket");
	}
	auto length = lapilli::text::to_utf16(id).size();
	if (length < 32 || length > 128 ||
	    (decide && ((str(input, "decision") != "grant" && str(input, "decision") != "deny") || !choices(input, true))))
		throw AppError(400, decide ? "ticket and decision are required" : "ticket is required");
	auto &redis = deps.sessions.redis();
	static const std::regex shape("[A-Za-z0-9_-]{32,128}");
	auto raw = std::regex_match(id, shape) ? redis.get(ticket_key(id)) : std::nullopt;
	auto record = raw ? lapilli::json::try_parse(*raw) : std::nullopt;
	if (!record || !record->is_object())
		throw AppError(404, "This consent request has expired. Sign in to the service again.",
		               "consent_ticket_expired");
	auto &t = *record;
	auto &actor = get(t, "authUser");
	auto user = str(actor, "userId"), channel = str(t, "channel");
	if (!is_uuid(user) || (channel != "browser" && channel != "service") || !get(t, "deliverAuthCode").is_boolean())
		unsupported();
	std::string viewer;
	if (auto token = core::jwt::extract_bearer(header)) {
		try {
			viewer = str(verify_user_token(deps.db, deps.config, *token, core::now_ms() / 1000), "sub");
		} catch (const Revoked &) {
			// Invalid optional bearer is treated as no session. Database failures still propagate.
		}
	}
	if (!viewer.empty() && viewer != user)
		throw AppError(403, "Signed in as a different user than the one who is logging in", "consent_session_required");
	if (viewer.empty() && (channel != "browser" || !is_cernere_frontend_origin(deps.config, ctx.origin)))
		throw AppError(401, "Sign in to Cernere to review this service's permissions", "consent_session_required");
	if (str(get(t, "subject"), "kind") != "project")
		unsupported();
	auto key = str(get(t, "subject"), "key");
	bool deny = str(input, "decision") == "deny";
	Json result, cont, subject;
	bool saved_fields = false;
	auto &binding = get(t, "authCodeBinding");
	std::string owner;
	deps.db.transaction([&](io::Database &db) {
		owner = resolve_service_subject(db, user).subject;
		auto p = resolve(db, owner, key, true);
		if (!decide) {
			result = p.description;
			return;
		}
		if (!deny && get(t, "declarationVersion") != p.requirement.at("view").at("version"))
			throw AppError(409, "Consent declaration changed. Sign in to the service again.",
			               "consent_declaration_changed");
		auto d = prepare(db, p, owner, deny ? "deny" : "grant", input);
		if (!d.errors.is_null()) {
			result = Json{
			    {"error", "Some fields are invalid"}, {"code", "signup_fields_invalid"}, {"fieldErrors", d.errors}};
			return;
		}
		cont = destination(get(t, "continuation"), binding);
		if (!deny && t.at("deliverAuthCode") == true && !cont.is_null())
			subject = code_subject(db, deps.config, actor, binding, p);
		if (redis.getdel(ticket_key(id)) != raw)
			throw AppError(409, "This consent request was already answered", "consent_ticket_used");
		save(db, redis, p, owner, deny ? "deny" : "grant", d);
		saved_fields = !d.values.is_null();
		if (!subject.is_null()) {
			auto updated = resolve(db, owner, key, true);
			if (updated.requirement.at("satisfied") != true || !updated.form.missing.empty())
				throw AppError(403, "Consent to this service's permissions is required", "consent_required");
			for (auto &v : get(get(p.definition, "user_data"), "columns"))
				if (!cmd::js_truthy(get(v, "_deleted"))) {
					db.query("INSERT INTO " + project_table(p.slug) +
					             "(user_id) VALUES($1) ON CONFLICT(user_id) DO NOTHING",
					         {owner});
					break;
				}
		}
	});
	if (decide) {
		if (result.contains("fieldErrors"))
			return {422, result, {}, {}};
		if (saved_fields)
			log_auth_event("signup_fields.saved", Json{{"userId", owner}, {"projectKey", key}});
		log_auth_event("consent.decided",
		               Json{{"userId", owner}, {"projectKey", key}, {"decision", deny ? "deny" : "grant"}});
		result = complete(cont, deny, subject.is_null() ? "" : issue_auth_code(redis, binding, subject));
	}
	return {200, result, {}, {}};
}
} // namespace cr::app

// Domain: platform-ops
// @implements SPEC-ADMIN-BOOTSTRAP
// @spec Excubitor Vault による秘密情報の管理 / project credential CLI
#include "app/operator_tools.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <regex>
#include <set>

#include "app/config.hpp"
#include "app/input_uuid.hpp"
#include "app/oidc_clients.hpp"
#include "app/service_keys.hpp"
#include "app/site_data.hpp"
#include "core/integer.hpp"
#include "io/pg.hpp"
#include "io/redis.hpp"
#include "lapilli/fs.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"

namespace cr::app::operators {

namespace {

using lapilli::text::js_trim;

std::string trimmed(const core::EnvSource& env, const char* name) { return js_trim(env(name).value_or("")); }

// ── 引数 ("--name 値" か "--name=値"。知らない名前・値の無い名前は断る) ──

class Options {
public:
	Options(const std::vector<std::string>& arguments, const std::set<std::string>& known, const std::set<std::string>& repeated = {}) {
		for (std::size_t i = 1; i < arguments.size(); ++i) {
			const auto& raw = arguments[i];
			const auto split = raw.find('=');
			const auto name = raw.starts_with("--") ? raw.substr(2, split == std::string::npos ? std::string::npos : split - 2) : std::string();
			if (!known.contains(name)) throw ToolError(usage());
			std::string value;
			if (split != std::string::npos) {
				value = raw.substr(split + 1);
			} else {
				if (++i == arguments.size() || arguments[i].starts_with("--")) throw ToolError(usage());
				value = arguments[i];
			}
			if (js_trim(value).empty() || (values_.contains(name) && !repeated.contains(name))) throw ToolError(usage());
			values_[name].push_back(value);
		}
	}
	[[nodiscard]] std::string need(const std::string& name) const {
		if (!values_.contains(name)) throw ToolError(usage());
		return values_.at(name).front();
	}
	[[nodiscard]] std::optional<std::string> maybe(const std::string& name) const { return values_.contains(name) ? std::optional(values_.at(name).front()) : std::nullopt; }
	[[nodiscard]] std::vector<std::string> all(const std::string& name) const { return values_.contains(name) ? values_.at(name) : std::vector<std::string>{}; }

private:
	std::map<std::string, std::vector<std::string>> values_;
};

ToolError settings_error(const std::string& code, const std::vector<std::string>& keys) {
	std::string kind = code;
	std::replace(kind.begin(), kind.end(), '_', '-');
	return ToolError("script-env: " + code + (keys.empty() ? "" : " [" + lapilli::text::js_join(keys, ", ") + "]"), kind);
}

std::string agent_token(const core::EnvSource& env) {
	if (const auto injected = trimmed(env, "EXCUBITOR_AGENT_TOKEN"); !injected.empty()) return injected;
	auto path = lapilli::fs::from_utf8(trimmed(env, "EXCUBITOR_AGENT_TOKEN_PATH"));
	if (path.empty()) {
		const auto roaming = env("APPDATA").value_or("");
		path = (roaming.empty() ? lapilli::fs::from_utf8(env("HOME").value_or("")) / ".config" : lapilli::fs::from_utf8(roaming)) / "Excubitor" / "secret-agent.token";
	}
	std::ifstream file(path, std::ios::binary);
	const auto token = js_trim(std::string(std::istreambuf_iterator<char>(file), {}));
	if (token.empty()) throw settings_error("no_token", {});
	return token;
}

/** DB と Redis に繋ぐ。引数の確かめが済んでから作る。 */
struct Stores {
	core::EnvSource env;
	io::PgPool db;
	explicit Stores(core::EnvSource source) : env(std::move(source)), db(env("DATABASE_URL").value()) {}
};

Outcome project_credentials(const std::vector<std::string>& arguments, const core::EnvSource& env, const Outbound& loopback, core::Steps& steps) {
	const bool registering = arguments[0] == "register-project";
	const Options options(arguments, {registering ? "file" : "project", "service", "vault-project", "env-prefix"});
	const auto input = options.need(registering ? "file" : "project");
	const VaultTarget target{options.need("service"), options.maybe("vault-project"), options.maybe("env-prefix")};
	credential_names("x", target.prefix); // 名前の誤りは、繋ぐ前に断る
	const auto endpoint = vault_endpoint(env);
	Json payload;
	std::string key;
	if (registering) {
		std::ifstream file(lapilli::fs::from_utf8(input), std::ios::binary);
		if (!file) throw ToolError("The definition file cannot be read");
		const auto parsed = lapilli::json::try_parse(std::string(std::istreambuf_iterator<char>(file), {}));
		if (!parsed || !parsed->is_object() || !parsed->contains("project") || !parsed->at("project").is_object() || !parsed->at("project").contains("key") ||
		    !parsed->at("project").at("key").is_string()) {
			throw ToolError("The definition file must be a JSON object with project.key");
		}
		payload = *parsed;
		key = payload.at("project").at("key").get<std::string>();
	}
	Json data{{"key", registering ? key : input}, {"reactivated", false}};
	core::StepSequence stages(steps, steps.root(), {"settings", "define", "save-vault", "commit"});
	try {
		stages.next();
		Stores stores(with_injected(env, {"DATABASE_URL", "REDIS_URL"}, loopback));
		stages.next();
		std::string client_id;
		// 資格を Vault に入れ終わるまで、DB の取引は開いたままにする。
		const DeliverCredentials deliver = [&](const ProjectCredentials& issued) {
			client_id = issued.client_id;
			stages.next(data);
			save_credentials(endpoint, issued, target, loopback, steps, stages.unit());
			stages.next(std::nullopt, core::StepEffect::committed);
		};
		if (!registering) {
			rotate_project_secret(stores.db, input, deliver);
		} else {
			io::Redis redis(io::parse_redis_url(stores.env("REDIS_URL").value(), std::nullopt));
			Config config;
			config.is_development = read_is_development(stores.env);
			SchemaChange change;
			change.create = change.trusted_operator = true;
			change.deliver = deliver;
			if (!update_schema(stores.db, redis, config, key, payload, change).contains("clientSecret")) {
				data["reactivated"] = true;
				stages.next(data, core::StepEffect::committed);
				stages.next();
				stages.finish();
				return {"Project reactivated; existing credentials and Vault bindings unchanged", std::move(data)};
			}
		}
		stages.finish(Json{{"clientId", client_id}}, core::StepEffect::committed);
	} catch (const core::StepStopped&) {
		stages.stop(core::StepEffect::none);
		throw;
	} catch (const std::exception& error) {
		// Vault の段の失敗は、その下の段が理由を持つ。
		if (stages.current() == "save-vault") {
			stages.finish();
		} else {
			stages.fail(step_failure(error, stages.current()));
		}
		throw;
	}
	return {"Project credentials saved to Excubitor Vault and Cernere DB", std::move(data)};
}

std::string grant_data_sharing(const std::vector<std::string>& arguments, const core::EnvSource& env, const Outbound& loopback) {
	const Options options(arguments, {"project", "grant-to", "modules", "columns", "access", "description"}, {"modules", "columns"});
	const auto project = options.need("project"), grantee = options.need("grant-to"), access = options.maybe("access").value_or("read");
	if (access != "read" && access != "readwrite") throw ToolError(usage());
	Stores stores(with_injected(env, {"DATABASE_URL", "REDIS_URL"}, loopback));
	const auto rows = stores.db.query("SELECT schema_definition::text FROM managed_projects WHERE key = $1", {project});
	if (rows.empty()) throw ToolError("project \"" + project + "\" not found");
	auto definition = lapilli::json::parse(*rows.rows[0][0]);
	Json shares = Json::array();
	if (definition.contains("data_sharing")) {
		for (const auto& share : definition.at("data_sharing")) {
			if (share.at("project_key") != grantee) shares.push_back(share);
		}
	}
	Json added{{"project_key", grantee}, {"access", access}};
	const auto modules = options.all("modules"), columns = options.all("columns");
	if (!modules.empty()) added["modules"] = modules;
	if (!columns.empty()) added["columns"] = columns;
	if (const auto description = options.maybe("description")) added["description"] = *description;
	shares.push_back(std::move(added));
	definition["data_sharing"] = std::move(shares);
	io::Redis redis(io::parse_redis_url(stores.env("REDIS_URL").value(), std::nullopt));
	Config config;
	config.is_development = read_is_development(stores.env);
	SchemaChange change;
	change.trusted_operator = true;
	update_schema(stores.db, redis, config, project, std::move(definition), change);
	return "data_sharing updated: " + project + " -> " + grantee + " (" + access + "; modules: " + (modules.empty() ? "all" : lapilli::text::js_join(modules, ", ")) +
	       "; columns: " + (columns.empty() ? "all in module scope" : lapilli::text::js_join(columns, ", ")) + ")";
}

std::string register_oidc_client(const std::vector<std::string>& arguments, const core::EnvSource& env, const Outbound& loopback) {
	const Options options(arguments, {"name", "redirect", "scopes"}, {"redirect"});
	Json input{{"name", options.need("name")}, {"redirectUris", options.all("redirect")}};
	if (options.all("redirect").empty()) throw ToolError(usage());
	if (const auto scopes = options.maybe("scopes")) {
		static const std::regex blank("\\s+");
		Json list = Json::array();
		for (std::sregex_token_iterator it(scopes->begin(), scopes->end(), blank, -1), end; it != end; ++it) {
			if (it->length() > 0) list.push_back(it->str());
		}
		input["scopes"] = std::move(list);
	}
	Stores stores(with_injected(env, {"DATABASE_URL"}, loopback));
	const auto made = oidc::register_client(stores.db, input, std::nullopt, false);
	const auto joined = [](const std::vector<std::string>& values, const char* by) { return lapilli::text::js_join(values, by); };
	// 秘密はここで 1 回だけ画面に出す (DB にはハッシュだけ)。
	return "OIDC client registered:\n\n  name           : " + made.client.name + "\n  client_id      : " + made.client.client_id + "\n  client_secret  : " +
	       made.secret.value_or("(none)") + "   <-- shown ONCE, store it now\n  redirect_uris  : " + joined(made.client.redirect_uris, ", ") +
	       "\n  scopes         : " + joined(made.client.scopes, " ") + "\n\nDiscovery URL: <CERNERE_PUBLIC_URL>/.well-known/openid-configuration";
}

// An operator confirms the fingerprint displayed by their own registration
// ceremony. It is not a bearer credential and cannot be presented over HTTP.
std::string approve_first_admin(const std::vector<std::string>& arguments, const core::EnvSource& env) {
	if (arguments.size() != 2 || arguments[1].size() != 64 ||
	    arguments[1].find_first_not_of("0123456789abcdef") != std::string::npos) throw ToolError(usage());
	if (trimmed(env, "DATABASE_URL").empty()) throw ToolError("Explicit administrative database required");
	Stores stores(env);
	if (stores.db.query("UPDATE public.first_admin_setup SET approval_sha256=$1, "
	                    "approved_until=clock_timestamp()+interval '120 seconds' WHERE singleton AND consumed_at IS NULL "
	                    "AND (approved_until IS NULL OR approved_until<=clock_timestamp()) "
	                    "AND NOT EXISTS (SELECT 1 FROM public.users) RETURNING singleton", {arguments[1]}).empty())
		throw ToolError("First administrator approval unavailable");
	return "Approved one direct passkey registration for up to 120 seconds";
}

std::string grant_admin_command(const std::vector<std::string>& arguments, const core::EnvSource& env, const Outbound& loopback) {
	if (arguments.size() != 2) throw ToolError(usage());
	const auto user = lapilli::text::ascii_lower(arguments[1]);
	if (!is_input_uuid(user)) throw ToolError("The user id must be a UUID");
	Stores stores(with_injected(env, {"DATABASE_URL"}, loopback));
	const auto result = grant_admin(stores.db, user);
	const auto passkeys = " (active passkeys: " + std::to_string(result.active_passkeys) + ")";
	return (result.changed ? "granted admin to " + user : user + " is already admin") + passkeys +
	       (result.active_passkeys < 2 ? "\nwarning: admin cannot use recovery QR; register a second passkey before relying on this account" : "");
}

// ── サービス間の接続の公開鍵と、つないでよい組 ──

std::string register_service_key(const std::vector<std::string>& arguments, const core::EnvSource& env, const Outbound& loopback) {
	const Options options(arguments, {"project", "public-key-file"});
	const auto project = options.need("project");
	std::ifstream file(lapilli::fs::from_utf8(options.need("public-key-file")), std::ios::binary);
	std::string pem(4097, '\0'); // 長すぎるものは、公開鍵として断る
	file.read(pem.data(), static_cast<std::streamsize>(pem.size()));
	if (file.bad() || !file.is_open()) throw ToolError("The public key file cannot be read");
	pem.resize(static_cast<std::size_t>(file.gcount()));
	Stores stores(with_injected(env, {"DATABASE_URL"}, loopback));
	const auto made = service_keys::register_key(stores.db, project, pem, std::nullopt);
	const auto text = [&made](const char* name) { return made.at(name).get<std::string>(); };
	return "service key registered: " + project + " (id: " + text("id") + "; fingerprint: " + text("fingerprint") + "; expires: " + text("expiresAt") + ")";
}

std::string revoke_service_key(const std::vector<std::string>& arguments, const core::EnvSource& env, const Outbound& loopback) {
	const Options options(arguments, {"id"});
	const auto id = options.need("id");
	Stores stores(with_injected(env, {"DATABASE_URL"}, loopback));
	return "service key revoked: " + service_keys::revoke_key(stores.db, id) + " (id: " + lapilli::text::ascii_lower(id) + ")";
}

std::string allow_service_link(const std::vector<std::string>& arguments, const core::EnvSource& env, const Outbound& loopback) {
	const Options options(arguments, {"from", "to", "allowed"});
	const auto from = options.need("from"), to = options.need("to"), allowed = options.need("allowed");
	if (allowed != "true" && allowed != "false") throw ToolError(usage());
	Stores stores(with_injected(env, {"DATABASE_URL"}, loopback));
	service_keys::allow(stores.db, from, to, allowed == "true");
	return "service link " + std::string(allowed == "true" ? "allowed: " : "refused: ") + from + " -> " + to;
}

std::string list_service_links(const std::vector<std::string>& arguments, const core::EnvSource& env, const Outbound& loopback) {
	const Options options(arguments, {});
	Stores stores(with_injected(env, {"DATABASE_URL"}, loopback));
	const auto found = service_keys::list(stores.db);
	std::string out = "keys:";
	for (const auto& key : found.at("keys")) {
		const auto text = [&key](const char* name) { return key.at(name).get<std::string>(); };
		const auto state = key.at("usable").get<bool>() ? "usable " : key.at("revokedAt").is_null() ? "expired" : "revoked";
		out += "\n  " + std::string(state) + "  " + text("projectKey") + "  id: " + text("id") + "  fingerprint: " + text("fingerprint") + "  expires: " + text("expiresAt");
	}
	out += "\npairs:";
	for (const auto& pair : found.at("pairs")) {
		out += "\n  " + pair.at("from").get<std::string>() + (pair.at("bidirectional").get<bool>() ? " <-> " : " -> ") + pair.at("to").get<std::string>();
	}
	return out;
}

std::string absolute_path(const Options& options, const std::string& name) {
	auto path = options.need(name);
	if (!path.starts_with('/')) throw site_data::SiteDataError("invalid_arguments", "--" + name + " must be an absolute path");
	return path;
}

Outcome export_data(const std::vector<std::string>& arguments, const core::EnvSource& env, const Outbound& loopback, core::Steps& steps) {
	const Options options(arguments, {"output"});
	const auto output = absolute_path(options, "output");
	const auto done = site_data::export_data(output, site_data::make_site(with_injected(env, {"DATABASE_URL"}, loopback)), steps);
	return {"[site-data-export] exported " + std::to_string(done.tables) + " tables (" + std::to_string(done.dump_bytes) + " dump bytes)",
	        Json{{"tables", done.tables}, {"bytes", done.bundle_bytes}, {"sha256", done.bundle_sha256}}};
}

Outcome import_data(const std::vector<std::string>& arguments, const core::EnvSource& env, const Outbound& loopback, core::Steps& steps) {
	const Options options(arguments, {"input", "sha256"});
	const auto input = absolute_path(options, "input"), digest = options.need("sha256");
	static const std::regex shape("[0-9a-f]{64}");
	if (!std::regex_match(digest, shape)) throw site_data::SiteDataError("invalid_arguments", "--sha256 must be 64 lowercase hex digits");
	const auto done = site_data::import_data(input, digest, site_data::make_site(with_injected(env, {"DATABASE_URL"}, loopback)), steps);
	return {"[site-data-import] imported " + std::to_string(done.tables) + " tables" + (done.backup ? "; previous database kept as " + *done.backup : ""),
	        Json{{"tables", done.tables}, {"backup", done.backup ? Json(*done.backup) : Json(nullptr)}}};
}

std::string camel_case(const std::string& name) {
	std::string out;
	for (std::size_t i = 0; i < name.size(); ++i) {
		if (name[i] == '-' && i + 1 < name.size()) {
			const char c = name[++i];
			out += c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
		} else {
			out += name[i];
		}
	}
	return out;
}

} // namespace

std::string usage() {
	return "usage:\n"
	       "  cernere-admin approve-first-admin <registration-sha256>\n"
	       "  cernere-admin grant-admin <userId>\n"
	       "  cernere-admin register-project --file <definition.json> --service <code> [--vault-project <id>] [--env-prefix <PREFIX>]\n"
	       "  cernere-admin rotate-project-secret --project <key> --service <code> [--vault-project <id>] [--env-prefix <PREFIX>]\n"
	       "  cernere-admin grant-data-sharing --project <key> --grant-to <key> [--columns <column> ...] [--modules <module> ...] [--access read|readwrite] "
	       "[--description <text>]\n"
	       "  cernere-admin register-oidc-client --name <name> --redirect <uri> [--redirect <uri> ...] [--scopes \"openid email profile\"]\n"
	       "  cernere-admin register-service-key --project <key> --public-key-file <path>\n"
	       "  cernere-admin revoke-service-key --id <key id>\n"
	       "  cernere-admin allow-service-link --from <key> --to <key> --allowed true|false\n"
	       "  cernere-admin list-service-links\n"
	       "  cernere-admin export-data --output <absolute path>\n"
	       "  cernere-admin import-data --input <absolute path> --sha256 <hex>\n"
	       "  cernere-admin register-project|rotate-project-secret|export-data|import-data --json   (fields and progress as JSON lines)";
}

std::string vault_endpoint(const core::EnvSource& env) {
	const auto url = trimmed(env, "EXCUBITOR_URL"), port = env("EXCUBITOR_PORT").value_or("");
	const bool digits = !port.empty() && port.find_first_not_of("0123456789") == std::string::npos;
	const auto parsed = !url.empty() ? lapilli::url::parse(url) : digits ? lapilli::url::parse("http://127.0.0.1:" + port) : std::nullopt;
	const bool local = parsed && (parsed->hostname == "127.0.0.1" || parsed->hostname == "localhost" || parsed->hostname == "[::1]");
	if (!local || parsed->protocol != "http:" || !parsed->username.empty() || !parsed->password.empty() || !parsed->search.empty() || !parsed->hash.empty() ||
	    parsed->pathname != "/" || parsed->port == "0") {
		throw ToolError("Set EXCUBITOR_URL or EXCUBITOR_PORT to the loopback Excubitor management endpoint");
	}
	return parsed->origin();
}

core::EnvSource with_injected(const core::EnvSource& env, const std::vector<std::string>& required, const Outbound& loopback) {
	std::vector<std::string> missing;
	std::copy_if(required.begin(), required.end(), std::back_inserter(missing), [&env](const std::string& key) { return trimmed(env, key.c_str()).empty(); });
	if (missing.empty()) return env;
	OutboundRequest request;
	request.method = "POST";
	try {
		request.url = vault_endpoint(env) + "/api/v1/secrets/resolve";
	} catch (const ToolError&) {
		throw settings_error("no_endpoint", {});
	}
	request.headers = {{"Content-Type", "application/json"}, {"Authorization", "Bearer " + agent_token(env)}};
	request.body = R"({"service":"cernere"})";
	OutboundResponse response;
	try {
		response = loopback(request);
	} catch (const std::exception&) {
		throw settings_error("unreachable", missing);
	}
	if (!response.ok()) {
		const char* code = response.status == 401 ? "unauthorized" : response.status == 403 ? "keys_not_bound" : response.status == 404 ? "no_mapping" : response.status == 502 ? "fetch_failed" : "http_error";
		throw settings_error(code, missing);
	}
	const auto body = response.json();
	const bool shaped = body && body->is_object() && body->contains("source") && body->at("source") == "vault" && body->contains("secrets");
	if (!shaped) throw settings_error("invalid_response", missing);
	static const std::regex name("[A-Z_][A-Z0-9_]*");
	std::map<std::string, std::string> added;
	const auto& secrets = body->at("secrets");
	if (!secrets.is_object()) throw settings_error("invalid_response", {});
	for (const auto& [key, value] : secrets.items()) {
		if (!std::regex_match(key, name) || !value.is_string() || value.get_ref<const std::string&>().contains('\0')) throw settings_error("invalid_response", {});
		if (!env(key)) added[key] = value.get<std::string>();
	}
	core::EnvSource filled = [env, added = std::move(added)](const std::string& key) -> std::optional<std::string> {
		if (auto value = env(key)) return value;
		const auto it = added.find(key);
		return it == added.end() ? std::nullopt : std::optional(it->second);
	};
	std::vector<std::string> unresolved;
	std::copy_if(required.begin(), required.end(), std::back_inserter(unresolved), [&filled](const std::string& key) { return trimmed(filled, key.c_str()).empty(); });
	if (!unresolved.empty()) throw settings_error("missing_env", unresolved);
	return filled;
}

std::pair<std::string, std::string> credential_names(const std::string& key, const std::optional<std::string>& prefix) {
	std::string resolved;
	if (prefix) {
		resolved = *prefix;
	} else if (lapilli::text::ascii_lower(key) == "aedilis") {
		resolved = "EXCUBITOR"; // Aedilis は Excubitor の起動用の資格情報を使ってきた
	} else {
		for (const char c : key) resolved += c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ? c : '_';
	}
	static const std::regex shape("[A-Z_][A-Z0-9_]*");
	if (!std::regex_match(resolved, shape)) throw ToolError("Invalid Vault credential prefix");
	return {resolved + "_CERNERE_CLIENT_ID", resolved + "_CERNERE_CLIENT_SECRET"};
}

void save_credentials(const std::string& endpoint, const ProjectCredentials& credentials, const VaultTarget& target, const Outbound& loopback,
                      core::Steps& steps, const std::string& parent) {
	// 相手の応答の本文や、内側の例外の文言は出さない。
	const ToolError failed("Vault credential save failed; Cernere DB was not updated", "vault-refused");
	core::StepSequence stages(steps, parent, {"read-bindings", "write-bindings", "write-id", "write-secret"});
	try {
		stages.next();
		const auto [id_name, secret_name] = credential_names(credentials.key, target.prefix);
		const auto query = target.project ? "?" + lapilli::url::serialize_query({{"project", *target.project}}) : std::string();
		const auto call = [&](const char* method, const std::string& path, const Json& body) {
			OutboundRequest request;
			request.method = method;
			request.url = endpoint + "/api/v1/vault" + path;
			if (!body.is_null()) {
				request.headers = {{"Content-Type", "application/json"}};
				request.body = lapilli::json::stringify(body);
			}
			auto response = loopback(request);
			if (!response.ok()) throw failed;
			return response;
		};
		const auto status = call("GET", "", nullptr).json().value();
		// 知らない project や崩れた応答を、空の紐付けとして上書きしない。
		const Json* scope = &status;
		if (target.project) {
			scope = nullptr;
			for (const auto& project : status.at("projects")) {
				if (project.at("id") == *target.project) scope = &project;
			}
			if (scope == nullptr) throw failed;
		} else if (!status.at("projects").is_array()) {
			throw failed;
		}
		std::vector<std::string> names;
		const auto& bindings = scope->at("bindings");
		if (!bindings.is_object()) throw failed;
		if (bindings.contains(target.service)) {
			for (const auto& entry : bindings.at(target.service)) names.push_back(entry.at("name").get<std::string>());
		}
		const auto before = names.size();
		for (const auto& name : {id_name, secret_name}) {
			if (std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
		}
		stages.next();
		const bool changed = names.size() != before;
		if (changed) call("PUT", "/bindings/" + lapilli::url::encode_uri_component(target.service) + query, Json{{"names", names}});
		stages.next(Json{{"changed", changed}}, changed ? core::StepEffect::committed : core::StepEffect::none);
		call("PUT", "/entries/" + id_name + query, Json{{"value", credentials.client_id}});
		stages.next(std::nullopt, core::StepEffect::committed);
		call("PUT", "/entries/" + secret_name + query, Json{{"value", credentials.client_secret}});
		stages.finish(std::nullopt, core::StepEffect::committed);
	} catch (const core::StepStopped&) {
		stages.stop(core::StepEffect::none);
		throw;
	} catch (const std::exception&) {
		// 書き込みの答えが来なければ、相手に届いたかどうかは分からない。
		stages.fail({"vault-refused", true, stages.current() == "read-bindings" ? core::StepEffect::none : core::StepEffect::unknown});
		throw failed;
	}
}

AdminGrant grant_admin(io::Database& db, const std::string& user_id) {
	AdminGrant out;
	db.transaction([&](io::Database& tx) {
		const auto user = tx.query("SELECT role = 'admin' AND access_status = 'active' FROM users WHERE id = $1 FOR UPDATE", {user_id});
		if (user.empty()) throw ToolError("User " + user_id + " not found");
		out.active_passkeys = core::require_integer<int>(*tx.query("SELECT count(*)::text FROM passkeys WHERE user_id = $1 AND revoked_at IS NULL", {user_id}).rows[0][0]);
		if (user.rows[0][0] == "t") return;
		tx.query("UPDATE users SET role = 'admin', access_status = 'active', access_revision = access_revision + 1, access_changed_at = now(), "
		         "auth_epoch = auth_epoch + 1, updated_at = now() WHERE id = $1",
		         {user_id});
		out.changed = true;
	});
	return out;
}

Outcome run(const std::vector<std::string>& arguments, const core::EnvSource& env, const Outbound& loopback, core::Steps& steps) {
	const auto name = arguments.empty() ? std::string() : arguments[0];
	const auto message_only = [](std::string message) { return Outcome{std::move(message), Json::object()}; };
	if (name == "approve-first-admin") return message_only(approve_first_admin(arguments, env));
	if (name == "grant-admin") return message_only(grant_admin_command(arguments, env, loopback));
	if (name == "register-project" || name == "rotate-project-secret") return project_credentials(arguments, env, loopback, steps);
	if (name == "grant-data-sharing") return message_only(grant_data_sharing(arguments, env, loopback));
	if (name == "register-oidc-client") return message_only(register_oidc_client(arguments, env, loopback));
	if (name == "register-service-key") return message_only(register_service_key(arguments, env, loopback));
	if (name == "revoke-service-key") return message_only(revoke_service_key(arguments, env, loopback));
	if (name == "allow-service-link") return message_only(allow_service_link(arguments, env, loopback));
	if (name == "list-service-links") return message_only(list_service_links(arguments, env, loopback));
	if (name == "export-data") return export_data(arguments, env, loopback, steps);
	if (name == "import-data") return import_data(arguments, env, loopback, steps);
	throw ToolError(usage());
}

const std::vector<ChainCommand>& chain_commands() {
	constexpr std::int64_t credentials_timeout = 120'000, transfer_timeout = 900'000;
	static const std::vector<ChainCommand> commands{
	    {"register-project", "project-register", {"file", "service", "vault-project", "env-prefix"}, credentials_timeout, false},
	    {"rotate-project-secret", "project-secret-rotate", {"project", "service", "vault-project", "env-prefix"}, credentials_timeout, false},
	    {"export-data", "site-data-export", {"output"}, transfer_timeout, true},
	    {"import-data", "site-data-import", {"input", "sha256"}, transfer_timeout, true},
	};
	return commands;
}

std::vector<std::string> arguments_from(const ChainCommand& command, const Json& fields) {
	std::vector<std::string> out{command.name};
	std::size_t known = 0;
	for (const auto& option : command.options) {
		const auto field = fields.find(camel_case(option));
		if (field == fields.end()) continue;
		if (!field->is_string()) throw ToolError("Field " + camel_case(option) + " must be a string");
		out.push_back("--" + option + "=" + field->get<std::string>());
		++known;
	}
	if (known != fields.size()) throw ToolError("An unknown field was given");
	return out;
}

core::StepFailure step_failure(const std::exception& error, const std::string& step) {
	if (const auto* tool = dynamic_cast<const ToolError*>(&error)) {
		static const std::set<std::string> again{"unreachable", "http-error", "fetch-failed", "invalid-response", "tool-failed", "tool-timeout", "database-changed", "vault-refused"};
		return {tool->kind(), again.contains(tool->kind()), core::StepEffect::none};
	}
	if (const auto* rejected = dynamic_cast<const AppError*>(&error); rejected != nullptr && rejected->status() < 500) {
		const char* kind = rejected->status() == 409 ? "already-exists" : rejected->status() == 404 ? "not-found" : "definition-invalid";
		return {kind, false, core::StepEffect::none};
	}
	// 確定の答えが届かなければ、DB に入ったかどうかは分からない。
	if (step == "commit") return {"commit-failed", true, core::StepEffect::unknown};
	if (const auto* database = dynamic_cast<const io::DbError*>(&error)) {
		const bool in_use = database->sqlstate() == "55006"; // object_in_use: 接続が残っている
		return {in_use ? "database-busy" : "database-failed", true, core::StepEffect::none};
	}
	return {"internal", false, core::StepEffect::none};
}

std::string failure_message(const std::exception& error) {
	if (dynamic_cast<const ToolError*>(&error) != nullptr) return error.what();
	// 入力の誤りの文言 (AppError) には、渡した値も秘密も入らない。
	if (const auto* rejected = dynamic_cast<const AppError*>(&error); rejected != nullptr && rejected->status() < 500) return rejected->what();
	return "Script operation failed; values are not displayed";
}

} // namespace cr::app::operators

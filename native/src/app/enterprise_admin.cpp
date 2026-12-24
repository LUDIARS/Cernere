// Domain: enterprise-authentication
// @implements SPEC-ENTERPRISE-ADMIN
// @implements SPEC-ENTERPRISE-CONNECTION
#include "app/enterprise_admin.hpp"

#include <algorithm>
#include <regex>

#include "app/command_util.hpp"
#include "app/enterprise_session.hpp"
#include "app/input_uuid.hpp"
#include "core/jwt.hpp"
#include "core/log.hpp"
#include "lapilli/text.hpp"

namespace cr::app::enterprise {

namespace {

// ── 入力の検査 (zod の strict と同じく、知らない項目があれば断る) ──

class Input {
public:
	Input(const Json& payload, const char* message, std::initializer_list<const char*> keys) : payload_(payload), message_(message) {
		require(payload.is_object() && payload.size() == keys.size() &&
		        std::all_of(keys.begin(), keys.end(), [&payload](const char* key) { return payload.contains(key); }));
	}
	void require(bool ok) const {
		if (!ok) throw AppError(400, message_);
	}
	[[nodiscard]] std::string text(const char* key, std::size_t max = 128) const {
		const auto& value = payload_.at(key);
		require(value.is_string());
		auto out = value.get<std::string>();
		const auto length = lapilli::text::js_length(out);
		require(length >= 1 && length <= max && !out.contains('\0'));
		return out;
	}
	[[nodiscard]] std::string uuid(const char* key) const {
		auto out = text(key);
		require(is_input_uuid(out));
		return lapilli::text::ascii_lower(out);
	}
	[[nodiscard]] std::string matching(const char* key, const std::regex& shape, std::size_t max) const {
		auto out = text(key, max);
		require(std::regex_match(out, shape));
		return out;
	}
	[[nodiscard]] bool boolean(const char* key) const {
		require(payload_.at(key).is_boolean());
		return payload_.at(key).get<bool>();
	}
	[[nodiscard]] std::string seconds(const char* key) const {
		const auto& value = payload_.at(key);
		require(core::jwt::is_js_integer(value));
		const double number = lapilli::json::js_number_value(value);
		require(number >= 60 && number <= 86400);
		return std::to_string(static_cast<int>(number));
	}

private:
	const Json& payload_;
	const char* message_;
};

const std::regex sha256_shape("[a-f0-9]{64}");

// ── 一覧 ────────────────────────────────────────────────────

struct Column {
	const char* name;
	char type; // s 文字列 / b 真偽 / j JSON / n 数
};

/** 列をそのままの順で JSON にする。 */
Json table(io::Database& db, const std::string& sql, const std::vector<Column>& columns, const io::PgParams& params = {}) {
	Json out = Json::array();
	for (const auto& row : db.query(sql, params).rows) {
		Json item = Json::object();
		for (std::size_t i = 0; i < columns.size(); ++i) {
			const auto& value = row[i];
			item[columns[i].name] = !value                    ? Json(nullptr)
			                        : columns[i].type == 'b' ? Json(*value == "t")
			                        : columns[i].type == 's' ? Json(*value)
			                                                 : lapilli::json::parse(*value);
		}
		out.push_back(std::move(item));
	}
	return out;
}

Json connections(io::Database& db, const std::string& where = {}, const io::PgParams& params = {}) {
	return table(db,
	             "SELECT project_key, organization_id, oidc_client_id, team_domain, audience, require_mfa, max_authentication_age, max_session_seconds, is_active, "
	             "revision, " + cmd::iso("updated_at") + " FROM enterprise_connections " + where + " ORDER BY project_key",
	             {{"projectKey", 's'}, {"organizationId", 's'}, {"oidcClientId", 's'}, {"teamDomain", 's'}, {"audience", 's'}, {"requireMfa", 'b'},
	              {"maxAuthenticationAge", 'n'}, {"maxSessionSeconds", 'n'}, {"isActive", 'b'}, {"revision", 's'}, {"updatedAt", 's'}}, params);
}

/** listEnterpriseConfiguration + listIdentitySuggestions。Cloudflare の subject は hash も一覧に出さない (提案だけ、確定に要るので出す)。 */
Json list(CommandContext& ctx) {
	auto& db = ctx.db;
	Json out = Json::object();
	out["connections"] = connections(db);
	out["identities"] = table(db, "SELECT project_key, user_id, is_active FROM enterprise_identities ORDER BY project_key, user_id",
	                          {{"projectKey", 's'}, {"userId", 's'}, {"isActive", 'b'}});
	out["organizations"] = table(db, "SELECT id, name FROM organizations ORDER BY created_at, id", {{"id", 's'}, {"name", 's'}});
	out["projects"] = table(db, "SELECT key, name, is_active FROM managed_projects ORDER BY key", {{"key", 's'}, {"name", 's'}, {"isActive", 'b'}});
	out["clients"] = table(db, "SELECT client_id, name, redirect_uris, is_active FROM oidc_clients ORDER BY created_at, client_id",
	                       {{"clientId", 's'}, {"name", 's'}, {"redirectUris", 'j'}, {"isActive", 'b'}});
	out["members"] = table(db, "SELECT m.organization_id, u.id, u.display_name, m.role FROM organization_members m JOIN users u ON u.id = m.user_id "
	                           "ORDER BY m.organization_id, m.joined_at, u.id",
	                       {{"organizationId", 's'}, {"userId", 's'}, {"name", 's'}, {"role", 's'}});
	out["suggestions"] = table(db, "SELECT s.project_key, s.subject_hash, s.user_id, u.display_name, " + cmd::iso("s.first_seen_at") + ", " + cmd::iso("s.last_seen_at") +
	                                   " FROM enterprise_identity_suggestions s JOIN users u ON u.id = s.user_id ORDER BY s.first_seen_at, s.subject_hash",
	                           {{"projectKey", 's'}, {"subjectHash", 's'}, {"userId", 's'}, {"name", 's'}, {"firstSeenAt", 's'}, {"lastSeenAt", 's'}});
	return out;
}

// ── 変更 ────────────────────────────────────────────────────

Json save_connection(CommandContext& ctx, const Json& p) {
	const Input in(p, "Invalid enterprise connection settings",
	               {"projectKey", "organizationId", "oidcClientId", "teamDomain", "audience", "requireMfa", "maxAuthenticationAge", "maxSessionSeconds", "isActive",
	                "expectedRevision"});
	static const std::regex team("[a-z0-9](?:[a-z0-9-]*[a-z0-9])?\\.cloudflareaccess\\.com");
	const auto key = in.text("projectKey"), org = in.uuid("organizationId"), client = in.text("oidcClientId");
	const auto domain = in.matching("teamDomain", team, 253), audience = in.matching("audience", sha256_shape, 64);
	const auto flag = [&in](const char* name) { return in.boolean(name) ? "true" : "false"; };
	const io::PgParams values{key, org, client, domain, audience, flag("requireMfa"), in.seconds("maxAuthenticationAge"), in.seconds("maxSessionSeconds"), flag("isActive")};
	const std::string expected = p.at("expectedRevision").is_null() ? "" : in.uuid("expectedRevision");
	Json saved;
	ctx.db.transaction([&](io::Database& tx) {
		const auto current = tx.query("SELECT revision, team_domain, organization_id FROM enterprise_connections WHERE project_key = $1 FOR UPDATE", {key});
		if ((current.empty() ? "" : *current.rows[0][0]) != expected) throw AppError(409, "Connection changed. Reload before saving.");
		const auto oidc = tx.query("SELECT redirect_uris, is_active FROM oidc_clients WHERE client_id = $1 FOR SHARE", {client});
		const auto project = tx.query("SELECT is_active FROM managed_projects WHERE key = $1 FOR SHARE", {key});
		const bool organization = !tx.query("SELECT id FROM organizations WHERE id = $1 FOR SHARE", {org}).empty();
		if (oidc.empty() || project.empty() || !organization || cmd::parse_jsonb(oidc.rows[0][0]) != Json::array({"https://" + domain + "/cdn-cgi/access/callback"})) {
			throw AppError(400, "Select a registered organization, project, and OIDC client with the exact Cloudflare callback");
		}
		if (p.at("isActive") == true && (oidc.rows[0][1] != "t" || project.rows[0][0] != "t")) throw AppError(400, "Activate the project and OIDC client first");
		const std::string sets = "organization_id=$2,oidc_client_id=$3,team_domain=$4,audience=$5,require_mfa=$6::boolean,max_authentication_age=$7::integer,"
		                         "max_session_seconds=$8::integer,is_active=$9::boolean,revision=gen_random_uuid(),updated_at=now()";
		const auto written = current.empty()
		                         ? tx.query("INSERT INTO enterprise_connections(project_key,organization_id,oidc_client_id,team_domain,audience,require_mfa,"
		                                    "max_authentication_age,max_session_seconds,is_active,revision) VALUES($1,$2,$3,$4,$5,$6::boolean,$7::integer,$8::integer,"
		                                    "$9::boolean,gen_random_uuid()) ON CONFLICT(project_key) DO NOTHING RETURNING project_key", values)
		                         : tx.query("UPDATE enterprise_connections SET " + sets + " WHERE project_key=$1 RETURNING project_key", values);
		if (written.empty()) throw AppError(409, "Connection changed. Reload before saving."); // 同時に作られた
		// team か組織が変わったら、前の信頼の範囲の対応付けを新しい側へ持ち込まない。
		if (!current.empty() && (*current.rows[0][1] != domain || *current.rows[0][2] != org)) {
			tx.query("DELETE FROM enterprise_identities WHERE project_key = $1", {key});
			tx.query("DELETE FROM enterprise_identity_suggestions WHERE project_key = $1", {key});
		}
		saved = connections(tx, "WHERE project_key = $1", {key}).at(0);
	});
	return saved;
}

/** 組織の一員であることと、subject が別の人のものでないことを確かめて対応付けを置き換える。 */
void assign(io::Database& tx, const std::string& key, const std::string& user, const std::string& digest, bool active) {
	const auto connection = tx.query("SELECT organization_id FROM enterprise_connections WHERE project_key = $1 FOR SHARE", {key});
	if (connection.empty()) throw AppError(404, "Enterprise connection not found");
	if (tx.query("SELECT user_id FROM organization_members WHERE organization_id = $1 AND user_id = $2 FOR SHARE", {connection.rows[0][0], user}).empty()) {
		throw AppError(400, "Add this user to the organization first");
	}
	const auto existing = tx.query("SELECT user_id FROM enterprise_identities WHERE project_key = $1 AND subject_hash = $2 FOR UPDATE", {key, digest});
	if (!existing.empty() && *existing.rows[0][0] != user) throw AppError(409, "Cloudflare subject is already assigned");
	tx.query("DELETE FROM enterprise_identities WHERE project_key = $1 AND user_id = $2", {key, user});
	tx.query("INSERT INTO enterprise_identities(project_key,user_id,subject_hash,is_active,revision) VALUES($1,$2,$3,$4::boolean,gen_random_uuid())",
	         {key, user, digest, active ? "true" : "false"});
}

Json save_identity(CommandContext& ctx, const Json& p) {
	const Input in(p, "Select a user and the Cloudflare subject UUID", {"projectKey", "userId", "cloudflareSubject", "isActive"});
	const auto key = in.text("projectKey"), user = in.uuid("userId");
	const auto subject = in.text("cloudflareSubject");
	in.require(is_input_uuid(subject));
	const auto digest = subject_hash(subject); // hash は渡された綴りのまま取る (Node 版と同じ)
	const bool active = in.boolean("isActive");
	ctx.db.transaction([&](io::Database& tx) { assign(tx, key, user, digest, active); });
	return Json{{"saved", true}};
}

/** ログインのときに残した提案を確定する。提案が別の人に変わっていれば断る。 */
Json accept_suggestion(CommandContext& ctx, const Json& p) {
	const Input in(p, "Select the suggestion to accept", {"projectKey", "userId", "subjectHash"});
	const auto key = in.text("projectKey"), user = in.uuid("userId"), digest = in.matching("subjectHash", sha256_shape, 64);
	ctx.db.transaction([&](io::Database& tx) {
		const auto suggestion = tx.query("SELECT user_id FROM enterprise_identity_suggestions WHERE project_key = $1 AND subject_hash = $2 FOR UPDATE", {key, digest});
		if (suggestion.empty() || *suggestion.rows[0][0] != user) throw AppError(404, "This suggestion no longer exists; reload");
		assign(tx, key, user, digest, true);
		tx.query("DELETE FROM enterprise_identity_suggestions WHERE project_key = $1 AND subject_hash = $2", {key, digest});
	});
	return Json{{"saved", true}};
}

Json revoke(CommandContext& ctx, const Json& p) {
	const Input in(p, "Select the project and user to revoke", {"projectKey", "userId"});
	return Json{{"revoked", revoke_user(ctx.db, in.text("projectKey"), in.uuid("userId"))}};
}

} // namespace

void register_admin_commands(Dispatcher& d) {
	const auto admin = [&d](const std::string& action, CommandHandler handler) {
		d.add("enterprise", action, [action, handler = std::move(handler)](CommandContext& ctx, const Json& p) {
			if (!is_effective_admin(ctx.db, ctx.user_id)) throw AppError(403, "System admin required");
			try {
				return handler(ctx, p);
			} catch (const AppError&) {
				throw;
			} catch (const std::exception& error) {
				const char* kind = dynamic_cast<const io::DbError*>(&error) != nullptr ? "database" : "internal";
				core::log::error("[enterprise] " + action + " failed: " + kind);
				throw AppError(503, "Enterprise configuration could not be saved or loaded. Reload and check the selected registrations.");
			}
		});
	};
	d.declare_module("enterprise", "Unknown enterprise administration action", false);
	admin("list", [](CommandContext& ctx, const Json&) { return list(ctx); });
	admin("save_connection", save_connection);
	admin("save_identity", save_identity);
	admin("accept_suggestion", accept_suggestion);
	admin("revoke_user", revoke);
}

} // namespace cr::app::enterprise

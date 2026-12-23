#include "app/edge_bindings.hpp"

#include <algorithm>
#include <array>
#include <regex>

#include "app/command_util.hpp"
#include "app/commands_self.hpp"
#include "core/time.hpp"
#include "lapilli/text.hpp"

namespace cr::app::edge {

namespace {

constexpr std::int64_t day_ms = 24LL * 60 * 60 * 1000;
constexpr std::int64_t default_stale_days = 90;
constexpr std::int64_t max_stale_days = 3650;
constexpr const char* stale_limit = "500";

[[noreturn]] void bad(const std::string& message) { throw AppError(400, message); }

std::vector<std::string> strings(const io::PgValue& raw) {
	std::vector<std::string> out;
	const Json list = cmd::parse_jsonb(raw);
	if (!list.is_array()) return out;
	for (const auto& item : list) {
		if (item.is_string()) out.push_back(item.get<std::string>());
	}
	return out;
}

std::vector<Binding> load(io::Database& db, const std::optional<std::string>& project_key) {
	const std::string columns =
	    "SELECT project_key,provider,team_domain,aud_tags::text,subject_claim,allowed_email_domains::text,provisioning,default_role,"
	    "admin_groups::text,fetch_identity,require_device_check,is_active," + cmd::iso("created_at") + " FROM edge_idp_bindings ";
	const auto rows = project_key ? db.query(columns + "WHERE project_key=$1", {*project_key})
	                              : db.query(columns + "ORDER BY created_at,project_key");
	std::vector<Binding> out;
	for (const auto& row : rows.rows) {
		out.push_back({*row[0], *row[1], *row[2], strings(row[3]), row[4], strings(row[5]), *row[6], *row[7], strings(row[8]),
		               row[9] == "t", row[10] == "t", row[11] == "t", *row[12]});
	}
	return out;
}

Binding require_binding(io::Database& db, const std::string& project_key) {
	auto found = load(db, project_key);
	if (found.empty()) throw AppError(404, "binding not found for project " + project_key);
	return std::move(found.front());
}

Json view(const Binding& b) {
	Json out = Json::object();
	out["projectKey"] = b.project_key;
	out["provider"] = b.provider;
	out["teamDomain"] = b.team_domain;
	out["audTags"] = b.aud_tags;
	out["subjectClaim"] = cmd::nullable(b.subject_claim);
	out["allowedEmailDomains"] = b.allowed_email_domains;
	out["provisioning"] = b.provisioning;
	out["defaultRole"] = b.default_role;
	out["adminGroups"] = b.admin_groups;
	out["fetchIdentity"] = b.fetch_identity;
	out["requireDeviceCheck"] = b.require_device_check;
	out["isActive"] = b.active;
	out["createdAt"] = b.created_at;
	return out;
}

// ── 入力の検査 ──────────────────────────────────────────────

std::string non_empty(const Json& value, const std::string& field) {
	auto text = value.is_string() ? lapilli::text::js_trim(value.get<std::string>()) : std::string();
	if (text.empty()) bad(field + " is required");
	return text;
}

std::string team_domain(const Json& value) {
	auto domain = lapilli::text::ascii_lower(non_empty(value, "teamDomain"));
	static const std::regex shape("[a-z0-9]([a-z0-9-]*[a-z0-9])?\\.cloudflareaccess\\.com");
	if (domain.size() > 253 || !std::regex_match(domain, shape)) bad("teamDomain must be <team>.cloudflareaccess.com");
	return domain;
}

std::vector<std::string> string_list(const Json& value, const std::string& field, bool required) {
	if (!value.is_array()) bad(field + " must be an array");
	std::vector<std::string> out;
	for (const auto& item : value) {
		if (!item.is_string()) bad(field + " must be an array of strings");
		auto text = lapilli::text::ascii_lower(lapilli::text::js_trim(item.get<std::string>()));
		if (!text.empty()) out.push_back(std::move(text));
	}
	// 空を許すと、Cloudflare 側の設定ミスに対する二重の確認が 1 枚減る。
	if (required && out.empty()) bad(field + " must not be empty");
	return out;
}

std::vector<std::string> admin_groups(const Json& value) {
	auto groups = string_list(value, "adminGroups", false);
	if (!groups.empty()) bad("adminGroups role mapping is unavailable until edge-managed role provenance is persisted");
	return groups;
}

std::string choice(const Json& value, std::initializer_list<const char*> allowed, const std::string& message) {
	const auto text = value.is_string() ? lapilli::text::js_trim(value.get<std::string>()) : std::string();
	if (std::none_of(allowed.begin(), allowed.end(), [&](const char* a) { return text == a; })) bad(message);
	return text;
}

std::string provisioning(const Json& value) {
	return choice(value, {"auto", "link_only", "invite_only"}, "provisioning must be one of auto / link_only / invite_only");
}

std::string default_role(const Json& value) {
	// 知らない役割を入れると、権限の判定が静かに壊れる。
	return choice(Json(lapilli::text::ascii_lower(non_empty(value, "defaultRole"))), {"general", "admin"},
	              "defaultRole must be one of general / admin");
}

bool boolean(const Json& value, const std::string& field) {
	if (!value.is_boolean()) bad(field + " must be a boolean");
	return value.get<bool>();
}

/** 渡された項目だけを検査して上書きする。register では必須の項目も見る。 */
void apply(Binding& b, const Json& p, bool require_all) {
	const Json missing;
	const auto given = [&](const char* key, bool required) -> const Json* {
		const Json* value = cmd::field(p, key);
		return value != nullptr ? value : required && require_all ? &missing : nullptr;
	};
	if (const auto* v = given("teamDomain", true)) b.team_domain = team_domain(*v);
	if (const auto* v = given("audTags", true)) b.aud_tags = string_list(*v, "audTags", true);
	if (const auto* v = given("allowedEmailDomains", true)) b.allowed_email_domains = string_list(*v, "allowedEmailDomains", true);
	if (const auto* v = given("provisioning", true)) b.provisioning = provisioning(*v);
	if (const auto* v = given("subjectClaim", false)) {
		b.subject_claim = v->is_null() ? std::nullopt : std::optional(non_empty(*v, "subjectClaim"));
	}
	if (const auto* v = given("defaultRole", false)) b.default_role = default_role(*v);
	if (const auto* v = given("adminGroups", false)) b.admin_groups = admin_groups(*v);
	if (const auto* v = given("fetchIdentity", false)) b.fetch_identity = boolean(*v, "fetchIdentity");
	if (const auto* v = given("requireDeviceCheck", false)) b.require_device_check = boolean(*v, "requireDeviceCheck");
}

/** 登録・更新で書く列の値 ($1 は project_key)。 */
io::PgParams values(const Binding& b) {
	const auto list = [](const std::vector<std::string>& items) { return lapilli::json::stringify(Json(items)); };
	return {b.project_key, b.team_domain, list(b.aud_tags), b.subject_claim, list(b.allowed_email_domains), b.provisioning,
	        b.default_role, list(b.admin_groups), b.fetch_identity ? "true" : "false", b.require_device_check ? "true" : "false"};
}

// ── 操作 ────────────────────────────────────────────────────

Json register_binding(CommandContext& ctx, const Json& p) {
	Binding b;
	const Json* key = cmd::field(p, "projectKey");
	b.project_key = non_empty(key != nullptr ? *key : Json(), "projectKey");
	b.default_role = "general";
	apply(b, p, true);
	const auto inserted = ctx.db.query(
	    "INSERT INTO edge_idp_bindings(project_key,provider,team_domain,aud_tags,subject_claim,allowed_email_domains,provisioning,"
	    "default_role,admin_groups,fetch_identity,require_device_check,is_active) "
	    "VALUES($1,'cf_access',$2,$3::jsonb,$4,$5::jsonb,$6,$7,$8::jsonb,$9::boolean,$10::boolean,true) "
	    "ON CONFLICT(project_key) DO NOTHING RETURNING project_key", values(b));
	if (inserted.empty()) throw AppError(409, "binding already exists for project " + b.project_key);
	return view(require_binding(ctx.db, b.project_key));
}

Json update_binding(CommandContext& ctx, const Json& p) {
	const auto key = cmd::require_str(p, "projectKey");
	Json out;
	ctx.db.transaction([&](io::Database& tx) {
		tx.query("SELECT project_key FROM edge_idp_bindings WHERE project_key=$1 FOR UPDATE", {key});
		Binding b = require_binding(tx, key);
		apply(b, p, false);
		tx.query("UPDATE edge_idp_bindings SET team_domain=$2,aud_tags=$3::jsonb,subject_claim=$4,allowed_email_domains=$5::jsonb,"
		         "provisioning=$6,default_role=$7,admin_groups=$8::jsonb,fetch_identity=$9::boolean,require_device_check=$10::boolean "
		         "WHERE project_key=$1", values(b));
		out = view(require_binding(tx, key));
	});
	return out;
}

Json set_active(CommandContext& ctx, const Json& p, bool active) {
	const auto key = cmd::require_str(p, "projectKey");
	ctx.db.query("UPDATE edge_idp_bindings SET is_active=$2::boolean WHERE project_key=$1", {key, active ? "true" : "false"});
	return view(require_binding(ctx.db, key));
}

/** 指定の日数より長くログインの無い人。どれも管理者が見て判断するための一覧で、自動では消さない。 */
Json stale_identities(CommandContext& ctx, const Json& p) {
	std::int64_t days = default_stale_days;
	if (const Json* value = cmd::field(p, "days")) {
		const double number = value->is_number() ? lapilli::json::js_number_value(*value) : 0;
		if (!(number >= 1 && number <= static_cast<double>(max_stale_days)) || number != static_cast<double>(static_cast<std::int64_t>(number))) {
			bad("days must be an integer between 1 and " + std::to_string(max_stale_days));
		}
		days = static_cast<std::int64_t>(number);
	}
	const std::int64_t now = core::now_ms();
	// 上限で切れるときに一番古い人が落ちないよう、古い順に並べる。
	const auto rows = ctx.db.query(
	    "SELECT e.user_id,e.email,u.display_name,e.team_domain," + cmd::iso("e.last_seen_at") +
	        ",floor(extract(epoch FROM e.last_seen_at)*1000)::bigint FROM edge_identities e JOIN users u ON u.id=e.user_id "
	        "WHERE e.last_seen_at < $1::timestamptz ORDER BY e.last_seen_at LIMIT " + stale_limit,
	    {core::to_iso8601(now - days * day_ms)});
	Json items = Json::array();
	for (const auto& row : rows.rows) {
		items.push_back(Json{{"userId", *row[0]}, {"email", *row[1]}, {"displayName", row[2].value_or("")}, {"teamDomain", *row[3]},
		                     {"lastSeenAt", *row[4]}, {"daysSinceSeen", (now - std::stoll(*row[5])) / day_ms}});
	}
	return Json{{"days", days}, {"items", items}};
}

/** 復旧できない削除なので、対象のメールアドレスを復唱させる。 */
Json purge_user(CommandContext& ctx, const Json& p) {
	const auto user = cmd::require_str(p, "userId");
	const auto normalize = [](const std::string& text) { return lapilli::text::ascii_lower(lapilli::text::js_trim(text)); };
	const auto confirmation = normalize(cmd::require_str(p, "confirmEmail"));
	const auto rows = is_uuid(user) ? ctx.db.query("SELECT email FROM users WHERE id=$1", {user}) : io::PgRows{};
	if (rows.empty()) throw AppError(404, "User not found");
	const auto email = normalize(rows.at(0, "email").value_or(""));
	if (email.empty() || email != confirmation) bad("confirmEmail does not match the target user");
	std::string owned;
	for (const auto& row : ctx.db.query("SELECT id FROM organizations WHERE created_by=$1 ORDER BY id", {user}).rows) {
		owned += (owned.empty() ? "" : ", ") + *row[0];
	}
	if (!owned.empty()) throw AppError(409, "owns_organizations: transfer ownership first (" + owned + ")");
	delete_user_account(ctx.db, user);
	return Json{{"ok", true}, {"userId", user}, {"email", email}};
}

} // namespace

std::optional<Binding> active_binding(io::Database& db, const std::string& project_key) {
	auto found = load(db, project_key);
	if (found.empty() || !found.front().active) return std::nullopt;
	return std::move(found.front());
}

void register_commands(Dispatcher& d) {
	const auto admin = [&d](const char* action, CommandHandler handler) {
		d.add("edge_idp", action, [handler = std::move(handler)](CommandContext& ctx, const Json& p) {
			if (!is_effective_admin(ctx.db, ctx.user_id)) throw AppError(403, "System admin required");
			return handler(ctx, p);
		});
	};
	d.declare_module("edge_idp", "Unknown edge_idp action", true, {});
	admin("list", [](CommandContext& ctx, const Json&) {
		Json out = Json::array();
		for (const auto& binding : load(ctx.db, std::nullopt)) out.push_back(view(binding));
		return out;
	});
	admin("register", register_binding);
	admin("update", update_binding);
	admin("enable", [](CommandContext& ctx, const Json& p) { return set_active(ctx, p, true); });
	admin("disable", [](CommandContext& ctx, const Json& p) { return set_active(ctx, p, false); });
	admin("stale_identities", stale_identities);
	admin("purge_user", purge_user);
}

} // namespace cr::app::edge

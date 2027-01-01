// Domain: authentication
// @implements SPEC-DEVICE-REVOCATION
// @implements SPEC-HQ-TEST-ACCOUNT-DELETION
// @spec 認証フロー一覧 / 利用許可 (許可制 案 A、2026-10-15)
#include <algorithm>

#include "app/enterprise_admin.hpp"
#include "app/service_connect.hpp"
#include "app/mcp.hpp"
#include "core/integer.hpp"
#include "lapilli/crypto.hpp"
#include "app/device.hpp"
#include "app/recovery.hpp"
#include "app/signup_fields.hpp"
#include "app/consent_flow.hpp"
#include "app/federation.hpp"
#include "app/input_uuid.hpp"
#include "app/security_event.hpp"
#include "core/jwt.hpp"
#include "app/commands_self.hpp"

#include "app/command_util.hpp"
#include "app/user_session.hpp"
#include "lapilli/text.hpp"

namespace cr::app {

namespace {

using namespace cmd;

// ── profile ──────────────────────────────────────────────────

const std::string profile_columns = "user_id::text AS user_id, role_title, bio, expertise::text AS expertise, "
                                    "hobbies::text AS hobbies, privacy::text AS privacy, " +
                                    iso("created_at") + " AS created_at, " + iso("updated_at") + " AS updated_at";

/** drizzle の select() と同じキー (schema の宣言順・camelCase)。行が無ければ null。 */
Json read_profile(io::Database& db, const std::string& user_id) {
	const auto rows = db.query("SELECT " + profile_columns + " FROM user_profiles WHERE user_id = $1 LIMIT 1", {user_id});
	if (rows.empty()) return nullptr;
	Json out = Json::object();
	out["userId"] = rows.at(0, "user_id").value_or("");
	out["roleTitle"] = rows.at(0, "role_title").value_or("");
	out["bio"] = rows.at(0, "bio").value_or("");
	out["expertise"] = parse_jsonb(rows.at(0, "expertise"));
	out["hobbies"] = parse_jsonb(rows.at(0, "hobbies"));
	out["privacy"] = parse_jsonb(rows.at(0, "privacy"));
	out["createdAt"] = rows.at(0, "created_at").value_or("");
	out["updatedAt"] = rows.at(0, "updated_at").value_or("");
	return out;
}

Json default_privacy() { return Json{{"bio", true}, {"roleTitle", true}, {"expertise", true}, {"hobbies", true}}; }

bool profile_exists(io::Database& db, const std::string& user_id) {
	return !db.query("SELECT 1 FROM user_profiles WHERE user_id = $1 LIMIT 1", {user_id}).empty();
}

Json profile_get(CommandContext& ctx, const Json&) {
	Json row = read_profile(ctx.db, ctx.user_id);
	if (!row.is_null()) return row;
	Json out = Json::object();
	out["userId"] = ctx.user_id;
	out["roleTitle"] = "";
	out["bio"] = "";
	out["expertise"] = Json::array();
	out["hobbies"] = Json::array();
	out["privacy"] = default_privacy();
	return out;
}

Json profile_set_display_name(CommandContext& ctx, const Json& p) {
	// z.object({ displayName: z.string().trim().min(1).max(80) }).strict()
	const auto bad = [] { return AppError(400, "displayName must be 1-80 characters"); };
	if (!p.is_object() || p.size() != 1 || !p.contains("displayName") || !p["displayName"].is_string()) throw bad();
	const std::string name = lapilli::text::js_trim(p["displayName"].get<std::string>());
	const auto len = lapilli::text::js_length(name);
	if (len < 1 || len > 80) throw bad();
	ctx.db.query("UPDATE users SET display_name = $1, display_name_source = 'user', updated_at = now() WHERE id = $2",
	             {name, ctx.user_id});
	return Json{{"displayName", name}};
}

bool is_string_array(const Json& v) {
	if (!v.is_array()) return false;
	for (const auto& e : v) {
		if (!e.is_string()) return false;
	}
	return true;
}

Json profile_update(CommandContext& ctx, const Json& p) {
	// Node 版は型を確かめずに書く (数値やオブジェクトも列へ渡る)。C++ 版は型が違えば 400 (PORTING.md §4)。
	const Json* role_title = field(p, "roleTitle");
	const Json* bio = field(p, "bio");
	const Json* expertise = field(p, "expertise");
	const Json* hobbies = field(p, "hobbies");
	if ((role_title && !role_title->is_string()) || (bio && !bio->is_string())) {
		throw AppError(400, "roleTitle and bio must be strings");
	}
	if ((expertise && !is_string_array(*expertise)) || (hobbies && !is_string_array(*hobbies))) {
		throw AppError(400, "expertise and hobbies must be arrays of strings");
	}
	if (!profile_exists(ctx.db, ctx.user_id)) {
		ctx.db.query("INSERT INTO user_profiles (user_id, role_title, bio, expertise, hobbies, privacy, created_at, updated_at) "
		             "VALUES ($1, $2, $3, $4::jsonb, $5::jsonb, $6::jsonb, now(), now())",
		             {ctx.user_id, role_title ? role_title->get<std::string>() : std::string(),
		              bio ? bio->get<std::string>() : std::string(),
		              lapilli::json::stringify(expertise ? *expertise : Json::array()),
		              lapilli::json::stringify(hobbies ? *hobbies : Json::array()),
		              lapilli::json::stringify(default_privacy())});
	} else {
		std::string sets = "updated_at = now()";
		io::PgParams params{ctx.user_id};
		const auto add = [&](const char* column, const std::string& value, const char* cast) {
			params.emplace_back(value);
			sets += std::string(", ") + column + " = $" + std::to_string(params.size()) + cast;
		};
		if (role_title) add("role_title", role_title->get<std::string>(), "");
		if (bio) add("bio", bio->get<std::string>(), "");
		if (expertise) add("expertise", lapilli::json::stringify(*expertise), "::jsonb");
		if (hobbies) add("hobbies", lapilli::json::stringify(*hobbies), "::jsonb");
		ctx.db.query("UPDATE user_profiles SET " + sets + " WHERE user_id = $1", params);
	}
	return read_profile(ctx.db, ctx.user_id);
}

Json profile_update_privacy(CommandContext& ctx, const Json& p) {
	// Node 版は真の値なら何でも保存する。C++ 版は真偽値だけのオブジェクトに限る (PORTING.md §4)。
	const Json* privacy = field(p, "privacy");
	bool ok = privacy && privacy->is_object();
	if (ok) {
		for (const auto& [k, v] : privacy->items()) {
			if (!v.is_boolean()) ok = false;
		}
	}
	if (!ok) throw AppError(400, "privacy object is required");
	const std::string value = lapilli::json::stringify(*privacy);
	if (!profile_exists(ctx.db, ctx.user_id)) {
		ctx.db.query("INSERT INTO user_profiles (user_id, privacy, created_at, updated_at) VALUES ($1, $2::jsonb, now(), now())",
		             {ctx.user_id, value});
	} else {
		ctx.db.query("UPDATE user_profiles SET privacy = $2::jsonb, updated_at = now() WHERE user_id = $1", {ctx.user_id, value});
	}
	return Json{{"ok", true}};
}

Json profile_list_optouts(CommandContext& ctx, const Json&) {
	const auto rows = ctx.db.query("SELECT service_id, category_key, " + iso("opted_out_at") +
	                                   " AS opted_out_at FROM user_data_optouts WHERE user_id = $1",
	                               {ctx.user_id});
	Json out = Json::array();
	for (std::size_t i = 0; i < rows.size(); ++i) {
		out.push_back(Json{{"serviceId", rows.at(i, "service_id").value_or("")},
		                   {"categoryKey", rows.at(i, "category_key").value_or("")},
		                   {"optedOutAt", rows.at(i, "opted_out_at").value_or("")}});
	}
	return out;
}

Json profile_optout(CommandContext& ctx, const Json& p) {
	const std::string service_id = require_str(p, "serviceId");
	const std::string category_key = require_str(p, "categoryKey");
	ctx.db.query("INSERT INTO user_data_optouts (user_id, service_id, category_key, opted_out_at) VALUES ($1, $2, $3, now()) "
	             "ON CONFLICT DO NOTHING",
	             {ctx.user_id, service_id, category_key});
	// 実データ削除 (core の personality カテゴリ)。
	if (service_id == "core" && category_key == "personality") {
		ctx.db.query("UPDATE user_profiles SET role_title = '', bio = '', expertise = '[]'::jsonb, hobbies = '[]'::jsonb, "
		             "updated_at = now() WHERE user_id = $1",
		             {ctx.user_id});
	}
	return Json{{"ok", true}};
}

Json profile_remove_optout(CommandContext& ctx, const Json& p) {
	const std::string service_id = require_str(p, "serviceId");
	const std::string category_key = require_str(p, "categoryKey");
	ctx.db.query("DELETE FROM user_data_optouts WHERE user_id = $1 AND service_id = $2 AND category_key = $3",
	             {ctx.user_id, service_id, category_key});
	return Json{{"ok", true}};
}

// ── user ─────────────────────────────────────────────────────

Json user_test_account_deletion(CommandContext&, const Json&) {
	return Json{{"enabled", hq_test_account_deletion_enabled(core::process_env())}};
}

Json user_get(CommandContext& ctx, const Json& p) {
	const std::string target = require_str(p, "userId");
	// users.id は UUID。形が違えば Node 版は Postgres の 22P02 をそのまま返す。C++ 版は見つからない扱い (PORTING.md §4)。
	if (!is_uuid(target)) throw AppError(404, "User not found");
	const auto rows = ctx.db.query("SELECT id::text AS id, login, display_name, avatar_url, role FROM users WHERE id = $1 LIMIT 1",
	                               {target});
	if (rows.empty()) throw AppError(404, "User not found");
	Json out = Json::object();
	out["id"] = rows.at(0, "id").value_or("");
	out["login"] = rows.at(0, "login").value_or("");
	out["displayName"] = rows.at(0, "display_name").value_or("");
	out["avatarUrl"] = nullable(rows.at(0, "avatar_url"));
	// role は本人と system admin にだけ返す。
	if (target == ctx.user_id || is_effective_admin(ctx.db, ctx.user_id)) {
		const auto role = load_effective_role(ctx.db, target);
		out["role"] = role ? role->role : rows.at(0, "role").value_or("general");
	}
	return out;
}

Json user_search(CommandContext& ctx, const Json& p) {
	const std::string query = require_str(p, "query");
	if (lapilli::text::js_length(query) < 2) throw AppError(400, "Query must be at least 2 characters");
	const std::string pattern = ilike_contains_pattern(query);
	const auto rows = ctx.db.query(
	    "SELECT id::text AS id, login, display_name, avatar_url FROM users WHERE login ILIKE $1 OR display_name ILIKE $1 LIMIT 10",
	    {pattern});
	Json out = Json::array();
	for (std::size_t i = 0; i < rows.size(); ++i) {
		Json u = Json::object();
		u["id"] = rows.at(i, "id").value_or("");
		u["login"] = rows.at(i, "login").value_or("");
		u["displayName"] = rows.at(i, "display_name").value_or("");
		u["avatarUrl"] = nullable(rows.at(i, "avatar_url"));
		out.push_back(std::move(u));
	}
	return out;
}

Json user_get_profile(CommandContext& ctx, const Json& p) {
	// 他ユーザーの公開プロフィール (privacy フィルタ付き)。
	const std::string target = require_str(p, "userId");
	if (!is_uuid(target)) throw AppError(404, "User not found");
	const auto rows = ctx.db.query("SELECT id::text AS id, display_name, avatar_url FROM users WHERE id = $1 LIMIT 1", {target});
	if (rows.empty()) throw AppError(404, "User not found");
	const Json profile = read_profile(ctx.db, target);
	const Json privacy = profile.is_null() ? default_privacy() : profile["privacy"];
	const auto shown = [&](const char* key) {
		if (!privacy.is_object()) return false;
		const auto it = privacy.find(key);
		return it != privacy.end() && js_truthy(*it);
	};
	Json out = Json::object();
	out["userId"] = rows.at(0, "id").value_or("");
	out["displayName"] = rows.at(0, "display_name").value_or("");
	out["avatarUrl"] = nullable(rows.at(0, "avatar_url"));
	// 隠した項目は Node 版 (undefined → JSON から落ちる) と同じくキーごと出さない。
	if (shown("roleTitle")) out["roleTitle"] = profile.is_null() ? Json("") : profile["roleTitle"];
	if (shown("bio")) out["bio"] = profile.is_null() ? Json("") : profile["bio"];
	if (shown("expertise")) out["expertise"] = profile.is_null() ? Json::array() : profile["expertise"];
	if (shown("hobbies")) out["hobbies"] = profile.is_null() ? Json::array() : profile["hobbies"];
	return out;
}

// ── security_event ───────────────────────────────────────────

/** 新しい順に 50 件。only は "login" (ログインだけ)、before は続きを読むときの、最後に読んだ出来事の id。 */
Json security_event_list(CommandContext& ctx, const Json& p) {
	constexpr std::size_t page = 50;
	const Json *only = cmd::field(p, "only"), *before = cmd::field(p, "before");
	if (only != nullptr && *only != "login") throw AppError(400, "only must be login");
	if (before != nullptr && !(before->is_string() && is_input_uuid(before->get<std::string>()))) throw AppError(400, "before must be an event id");
	std::vector<std::optional<std::string>> values{ctx.user_id};
	std::string narrowed;
	// 回復が済むと、その端末はそのままログインする。
	if (only != nullptr) narrowed += " AND kind IN ('session.new', 'recovery.completed')";
	if (before != nullptr) {
		narrowed += " AND (created_at, id) < (SELECT created_at, id FROM security_events WHERE id = $2 AND user_id = $1)";
		values.emplace_back(before->get<std::string>());
	}
	const auto rows = ctx.db.query("SELECT id::text AS id, kind, severity, detail::text AS detail, ip, " + iso("created_at") +
	                                   " AS created_at FROM security_events WHERE user_id = $1" + narrowed +
	                                   " ORDER BY security_events.created_at DESC, security_events.id DESC LIMIT " + std::to_string(page + 1),
	                               values);
	Json events = Json::array();
	for (std::size_t i = 0; i < std::min(rows.size(), page); ++i) {
		events.push_back(Json{{"id", rows.at(i, "id").value_or("")},
		                      {"kind", rows.at(i, "kind").value_or("")},
		                      {"severity", rows.at(i, "severity").value_or("")},
		                      {"detail", parse_jsonb(rows.at(i, "detail"))},
		                      {"ip", cmd::nullable(rows.at(i, "ip"))},
		                      {"createdAt", rows.at(i, "created_at").value_or("")}});
	}
	return Json{{"events", std::move(events)}, {"more", rows.size() > page}};
}

// ── user_access ──────────────────────────────────────────────

std::string parse_access_status(const io::PgValue& v) {
	return v == std::optional<std::string>("pending") || v == std::optional<std::string>("active") ? *v : "locked";
}

Json user_access_status(CommandContext& ctx, const Json&) {
	// getMyAccess + 連携しているアカウントは主の許可状態で表示する (account-federation §3)。
	const auto state = current_user_state(ctx.db, ctx.user_id);
	const auto rows = ctx.db.query("SELECT id::text AS id, state, purpose, " + iso("created_at") +
	                                   " AS created_at FROM registration_requests WHERE user_id = $1 ORDER BY created_at DESC LIMIT 1",
	                               {ctx.user_id});
	Json out = Json::object();
	out["status"] = state.effective_access_status;
	if (rows.empty()) {
		out["request"] = nullptr;
	} else {
		out["request"] = Json{{"id", rows.at(0, "id").value_or("")},
		                      {"state", rows.at(0, "state").value_or("")},
		                      {"purpose", rows.at(0, "purpose").value_or("")},
		                      {"createdAt", rows.at(0, "created_at").value_or("")}};
	}
	return out;
}

Json user_access_apply(CommandContext& ctx, const Json& p) {
	// z.object({ purpose: z.string() }).strict() → z.string().trim().min(1).max(500)
	if (!p.is_object() || p.size() != 1 || !p.contains("purpose") || !p["purpose"].is_string()) {
		throw AppError(400, "purpose is required");
	}
	const std::string purpose = lapilli::text::js_trim(p["purpose"].get<std::string>());
	const auto len = lapilli::text::js_length(purpose);
	if (len < 1 || len > 500) throw AppError(400, "Describe how you will use Cernere (1-500 characters)");
	std::string request_id;
	ctx.db.transaction([&](io::Database& tx) {
		const auto user = tx.query("SELECT access_status FROM users WHERE id = $1 FOR UPDATE", {ctx.user_id});
		if (user.empty() || parse_access_status(user.at(0, "access_status")) != "pending") {
			throw AppError(409, "Only accounts waiting for approval can apply");
		}
		if (!tx.query("SELECT 1 FROM registration_requests WHERE user_id = $1 AND state = 'open' LIMIT 1", {ctx.user_id}).empty()) {
			throw AppError(409, "A request is already waiting for review");
		}
		request_id = random_uuid();
		tx.query("INSERT INTO registration_requests (id, user_id, state, purpose) VALUES ($1, $2, 'open', $3)",
		         {request_id, ctx.user_id, purpose});
	});
	return Json{{"requestId", request_id}};
}

Json user_access_withdraw(CommandContext& ctx, const Json&) {
	const auto rows = ctx.db.query("UPDATE registration_requests SET state = 'withdrawn', decided_at = now() "
	                               "WHERE user_id = $1 AND state = 'open' RETURNING id",
	                               {ctx.user_id});
	return Json{{"withdrawn", !rows.empty()}};
}

void put_review_origin(Json& out, const io::PgValue& origin) {
	const Json fields = access_review_origin(origin); // 一時オブジェクトの items() を回すと寿命が切れる
	for (const auto& [k, v] : fields.items()) out[k] = v;
}

// auth/user-access.ts decideAccess. The dispatcher has already consumed a fresh,
// session-bound proof scoped to the target account.
Json user_access_decide(CommandContext &ctx, const Json &p) {
	struct Change {
		std::string from, to, event;
	};
	static const std::map<std::string, Change> changes{{"approve", {"pending", "active", "access.approved"}},
	                                                   {"reject", {"pending", "locked", "access.rejected"}},
	                                                   {"lock", {"", "locked", "access.locked"}},
	                                                   {"unlock", {"locked", "active", "access.unlocked"}}};
	auto text = [&](const char *k) -> std::string {
		auto v = field(p, k);
		return v && v->is_string() ? v->get<std::string>() : "";
	};
	auto id = lapilli::text::ascii_lower(text("userId")), choice = text("decision"),
	     reason = lapilli::text::js_trim(text("reasonCode"));
	auto revision = field(p, "expectedRevision");
	auto rule = changes.find(choice);
	if (!p.is_object() || p.size() != 4 || !is_input_uuid(id) || rule == changes.end() || !revision ||
	    !core::jwt::is_js_safe_integer(*revision) || *revision < 0 || reason.empty() ||
	    lapilli::text::to_utf16(reason).size() > 64)
		throw AppError(400, "userId, decision, expectedRevision and reasonCode are required");
	if (lapilli::text::ascii_lower(ctx.user_id) == id)
		throw AppError(403, "You cannot decide your own access");
	auto &change = rule->second;
	Json result;
	ctx.db.transaction([&](io::Database &tx) {
		// Include active administrators when locking, so parallel decisions cannot both remove the last one.
		tx.query("SELECT id FROM users WHERE id IN ($1,$2) OR ($3::boolean AND role='admin' AND "
		         "access_status='active') ORDER BY id FOR UPDATE",
		         {ctx.user_id, id, change.to == "locked" ? "true" : "false"});
		auto actor = load_effective_role(tx, ctx.user_id);
		if (!actor || actor->role != "admin" || actor->own_access_status != "active")
			throw AppError(403, "An active administrator is required");
		auto target = tx.query(
		    "SELECT access_revision,role,registration_origin,registration_place_id FROM users WHERE id=$1", {id});
		if (target.empty())
			throw AppError(404, "User not found");
		auto &row = target.rows.front();
		auto before = get_access_status(tx, id);
		auto rev = core::require_integer<std::int64_t>(*row[0]);
		if (rev != revision->get<std::int64_t>())
			throw AppError(409, "This account changed since you loaded it; reload and try again",
			               "access_revision_conflict");
		if (choice == "lock" ? before == "locked" : before != change.from)
			throw AppError(409, "Cannot " + choice + " an account that is " + before);
		if (change.to == "locked" && row[1] == "admin" && before == "active" &&
		    tx.query("SELECT 1 FROM users WHERE role='admin' AND access_status='active' AND id<>$1 LIMIT 1", {id})
		        .empty())
			throw AppError(409, "The last active administrator cannot be locked here");
		tx.query("UPDATE users SET "
		         "access_status=$2,access_revision=access_revision+1,access_changed_at=now(),auth_epoch=auth_epoch+1,"
		         "updated_at=now() WHERE id=$1",
		         {id, change.to});
		if (change.to == "locked") {
			tx.query("UPDATE device_credentials SET revoked_at=now(),revoked_reason='admin' WHERE user_id=$1 AND "
			         "revoked_at IS NULL",
			         {id});
			tx.query("DELETE FROM refresh_sessions WHERE user_id=$1", {id});
			tx.query("UPDATE device_pairings SET revoked_at=now() WHERE user_id=$1 AND approved_at IS NULL AND "
			         "revoked_at IS NULL",
			         {id});
			tx.query("UPDATE recovery_requests SET cancelled_at=now() WHERE user_id=$1 AND completed_at IS NULL AND "
			         "cancelled_at IS NULL",
			         {id});
		}
		if (choice == "approve" && row[2] == "discord_vob" && row[3] && !row[3]->empty())
			tx.query("INSERT INTO organization_members(organization_id,user_id,role,joined_at) "
			         "VALUES($1,$2,'member',now()) ON CONFLICT DO NOTHING",
			         {row[3], id});
		auto open =
		    tx.query("SELECT id FROM registration_requests WHERE user_id=$1 AND state='open' LIMIT 1 FOR UPDATE", {id});
		io::PgValue request;
		if (!open.empty()) {
			request = open.rows.front()[0];
			if (choice != "unlock")
				tx.query("UPDATE registration_requests SET state=$2,decided_at=now() WHERE id=$1",
				         {request, choice == "approve" ? "approved" : "rejected"});
		}
		tx.query("INSERT INTO "
		         "access_decisions(id,actor_user_id,target_user_id,expected_revision,before_status,after_status,reason_"
		         "code,request_id) VALUES($1,$2,$3,$4,$5,$6,$7,$8)",
		         {random_uuid(), ctx.user_id, id, std::to_string(rev), before, change.to, reason, request});
		record_security_event(tx, id, change.event, Json::object());
		result = Json{{"status", change.to}, {"revision", rev + 1}};
	});
	return result;
}

Json user_access_list(CommandContext& ctx, const Json& p) {
	// z.object({ status: z.enum([...]) }).strict()、payload が無ければ { status: "requests" }。
	std::string status = "requests";
	if (!p.is_null()) {
		const bool ok = p.is_object() && p.size() == 1 && p.contains("status") && p["status"].is_string();
		status = ok ? p["status"].get<std::string>() : "";
		if (status != "requests" && status != "pending" && status != "active" && status != "locked") {
			throw AppError(400, "status must be requests, pending, active or locked");
		}
	}
	// requireActiveAdmin: 有効な role が admin で、自分の許可状態が active。
	const auto actor = load_effective_role(ctx.db, ctx.user_id);
	if (!actor || actor->role != "admin" || actor->own_access_status != "active") {
		throw AppError(403, "An active administrator is required");
	}
	io::PgParams params;
	std::string where = "r.id IS NOT NULL";
	if (status != "requests") {
		params.emplace_back(status);
		where = "u.access_status = $1";
	}
	const auto rows = ctx.db.query(
	    "SELECT u.id::text AS user_id, u.display_name, u.access_status, u.access_revision::text AS revision, " +
	        iso("u.created_at") + " AS created_at, u.registration_origin, u.registration_place_id, r.id::text AS request_id, "
	        "r.purpose, " + iso("r.created_at") + " AS requested_at, v.discord_user_id, " + iso("v.guild_joined_at") +
	        " AS guild_joined_at, v.requires_approval "
	        "FROM users u "
	        "LEFT JOIN vob_registration_tokens v ON v.consumed_by_user_id = u.id "
	        "LEFT JOIN registration_requests r ON r.user_id = u.id AND r.state = 'open' "
	        "WHERE " + where + " ORDER BY u.created_at ASC LIMIT 200",
	    params);
	bool any_requires_approval = false;
	for (std::size_t i = 0; i < rows.size(); ++i) {
		if (rows.at(i, "requires_approval") == std::optional<std::string>("t")) any_requires_approval = true;
	}
	long long approval_window_days = 0;
	if (any_requires_approval) {
		const auto s = ctx.db.query("SELECT approval_window_days::text AS days FROM discord_bot_settings WHERE id = 1 LIMIT 1");
		approval_window_days = s.empty() ? 7 : core::require_integer<std::int64_t>(s.at(0, "days").value_or("7"));
	}
	Json items = Json::array();
	for (std::size_t i = 0; i < rows.size(); ++i) {
		Json item = Json::object();
		item["userId"] = rows.at(i, "user_id").value_or("");
		item["displayName"] = rows.at(i, "display_name").value_or("");
		item["status"] = parse_access_status(rows.at(i, "access_status"));
		item["revision"] = core::require_integer<std::int64_t>(rows.at(i, "revision").value_or("0"));
		item["createdAt"] = rows.at(i, "created_at").value_or("");
		put_review_origin(item, rows.at(i, "registration_origin"));
		item["registrationPlaceId"] = nullable(rows.at(i, "registration_place_id"));
		if (const auto discord = rows.at(i, "discord_user_id")) {
			item["vob"] = Json{{"discordUserId", *discord},
			                   {"guildJoinedAt", nullable(rows.at(i, "guild_joined_at"))},
			                   {"requiresApproval", rows.at(i, "requires_approval") == std::optional<std::string>("t")},
			                   {"approvalWindowDays", approval_window_days}};
		} else {
			item["vob"] = nullptr;
		}
		if (const auto request = rows.at(i, "request_id")) {
			item["request"] = Json{{"id", *request},
			                       {"purpose", rows.at(i, "purpose").value_or("")},
			                       {"createdAt", rows.at(i, "requested_at").value_or("")}};
		} else {
			item["request"] = nullptr;
		}
		items.push_back(std::move(item));
	}
	return Json{{"items", std::move(items)}};
}

// ── device_session ───────────────────────────────────────────
void detach_account(io::Database &tx, const std::string &target) {
	auto membership = tx.query("SELECT f.id FROM account_federations f JOIN account_federation_members m ON "
	                           "m.federation_id=f.id WHERE m.user_id=$1 FOR UPDATE OF f",
	                           {target});
	if (membership.empty())
		return;
	auto id = *membership.rows[0][0];
	auto members = tx.query("SELECT user_id FROM account_federation_members WHERE federation_id=$1 AND user_id<>$2 "
	                        "ORDER BY joined_at,user_id",
	                        {id, target});
	if (tx.query("DELETE FROM account_federation_members WHERE federation_id=$1 AND user_id=$2 RETURNING user_id",
	             {id, target})
	        .empty())
		throw AppError(409, "Federation membership changed");
	tx.query("INSERT INTO account_federation_events(id,federation_id,action,actor_user_id,target_user_id) "
	         "VALUES(gen_random_uuid(),$1,'leave',$2,$2)",
	         {id, target});
	if (members.size() <= 1)
		tx.query("DELETE FROM account_federations WHERE id=$1", {id});
	else
		tx.query("UPDATE account_federations SET revision=revision+1, primary_user_id=CASE WHEN primary_user_id=$2 "
		         "THEN $3::uuid ELSE primary_user_id END WHERE id=$1",
		         {id, target, members.rows[0][0]});
	for (auto &r : members.rows)
		record_security_event(tx, *r[0], "federation.left", Json::object());
}
} // namespace

Json delete_user_account(io::Database &db, const std::string &target) {
	if (!is_uuid(target))
		throw AppError(404, "User not found");
	db.transaction([&](io::Database &tx) {
		tx.query("SELECT pg_advisory_xact_lock(hashtextextended($1,0))",
		         {"face-consent:" + lapilli::text::ascii_lower(target)});
		if (tx.query("SELECT id FROM users WHERE id=$1 FOR UPDATE", {target}).empty())
			throw AppError(404, "User not found");
		if (!tx.query("SELECT id FROM organizations WHERE created_by=$1 LIMIT 1", {target}).empty())
			throw AppError(409, "User owns organizations and cannot be deleted");
		// Include previously withdrawn facilities. Revocations must survive the account cascade.
		tx.query("INSERT INTO face_revocations(id,user_id,facility_id,reason) SELECT "
		         "gen_random_uuid(),$1::uuid,facility_id,'account_deleted' FROM (SELECT DISTINCT facility_id FROM "
		         "face_consents WHERE user_id=$1) AS affected",
		         {target});
		tx.query("DELETE FROM operation_logs WHERE user_id=$1", {target});
		tx.query("UPDATE project_definition_history SET applied_by=NULL WHERE applied_by=$1", {target});
		detach_account(tx, target);
		tx.query("DELETE FROM users WHERE id=$1", {target});
	});
	return Json{{"ok", true}, {"userId", target}};
}

namespace {
Json delete_account(CommandContext &ctx, const Json &p) {
	if (p.contains("hqTest") && p.at("hqTest") == true) {
		if (!hq_test_account_deletion_enabled(core::process_env()))
			throw AppError(403, "Test account deletion is unavailable");
		if (p.contains("userId") || !p.contains("confirmation") || p.at("confirmation") != "DELETE")
			throw AppError(400, "Confirm deletion of your own test account with DELETE");
	}
	auto target = deletion_target(p, ctx.user_id);
	if (target != ctx.user_id && !is_effective_admin(ctx.db, ctx.user_id))
		throw AppError(403, "System admin required");
	return delete_user_account(ctx.db, target);
}
Json revoke_device(CommandContext &ctx, const Json &p) {
	auto id = require_str(p, "deviceId");
	if (p.size() != 1 || !is_input_uuid(id))
		throw AppError(400, "Invalid device selection");
	auto rows = ctx.db.query("UPDATE device_credentials SET revoked_at=now(),revoked_reason='logout' WHERE user_id=$1 "
	                         "AND id=$2 AND revoked_at IS NULL RETURNING id",
	                         {ctx.user_id, id});
	return Json{{"revoked", !rows.empty()}};
}
Json revoke_all(CommandContext &ctx, const Json &) {
	std::size_t count = 0;
	ctx.db.transaction([&](io::Database &tx) {
		tx.query("SELECT id FROM users WHERE id=$1 FOR UPDATE", {ctx.user_id});
		count = tx.query("UPDATE device_credentials SET revoked_at=now(),revoked_reason='logout' WHERE user_id=$1 AND "
		                 "revoked_at IS NULL RETURNING id",
		                 {ctx.user_id})
		            .size();
		tx.query("UPDATE users SET auth_epoch=auth_epoch+1,mfa_revision=mfa_revision+1 WHERE id=$1", {ctx.user_id});
		tx.query("DELETE FROM refresh_sessions WHERE user_id=$1", {ctx.user_id});
		record_security_event(tx, ctx.user_id, "session.revoke_all", Json::object());
	});
	return Json{{"revoked", count}};
}

// notify/alert-targets.ts. start (確認番号の送信) は notify.cpp。
Json alert_list(CommandContext &ctx, const Json &) {
	auto links = ctx.db.query("SELECT discord_id FROM users WHERE id=$1", {ctx.user_id});
	if (links.empty()) throw AppError(401, "User not found");
	const auto &u = links.rows.front();
	auto targets = Json::array();
	auto rows = ctx.db.query("SELECT channel,verified_at,degraded_at FROM login_alert_targets "
	                         "WHERE user_id=$1 AND channel='discord' AND removed_at IS NULL", {ctx.user_id});
	for (const auto &r : rows.rows)
		targets.push_back(Json{{"channel", *r[0]}, {"verified", r[1].has_value()}, {"degraded", r[2].has_value()}});
	return Json{{"targets", targets}, {"linked", {{"discord", !u[0].value_or("").empty()}}}};
}
Json alert_change(CommandContext &ctx, const Json &p, bool remove) {
	if (!p.is_object() || p.size() != (remove ? 1u : 2u) || !p.contains("channel") ||
	    p.at("channel") != "discord" ||
	    (!remove && (!p.contains("code") || !p.at("code").is_string() || p.at("code").get<std::string>().size() > 16)))
		throw AppError(400, remove ? "channel must be discord" : "channel and code are required");
	auto channel = p.at("channel").get<std::string>();
	auto code = remove ? std::string{} : p.at("code").get<std::string>();
	if (!remove && (code.size() != 6 || code.find_first_not_of("0123456789") != std::string::npos))
		throw AppError(400, "Enter the 6-digit code");
	bool changed = false, mismatch = false;
	ctx.db.transaction([&](io::Database &tx) {
		auto user = tx.query("SELECT discord_id FROM users WHERE id=$1 FOR UPDATE", {ctx.user_id});
		if (user.empty()) throw AppError(401, "User not found");
		auto rows = tx.query("SELECT id,verified_at,verification_digest,address,"
		                     "(verification_expires_at>clock_timestamp() AND verification_attempts<5) "
		                     "FROM login_alert_targets WHERE user_id=$1 AND channel=$2 AND removed_at IS NULL FOR UPDATE",
		                     {ctx.user_id, channel});
		if (remove && rows.empty()) return;
		if (rows.size() != 1) throw AppError(401, "The code has expired; send a new one");
		const auto &r = rows.rows.front();
		Json detail{{"channel", channel}};
		if (remove) {
			if (r[1]) record_security_event(tx, ctx.user_id, "alert_target.removed", detail);
			tx.query("UPDATE login_alert_targets SET removed_at=now() WHERE id=$1", {r[0]});
		} else {
			const auto &address = user.rows.front()[0];
			if (r[1] || !r[2] || address.value_or("").empty() || address != r[3] || r[4] != "t")
				throw AppError(401, "The code has expired; send a new one");
			auto digest = lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(*r[0] + ":" + code));
			if (!lapilli::crypto::constant_time_equal(*r[2], digest)) {
				tx.query("UPDATE login_alert_targets SET verification_attempts=verification_attempts+1 WHERE id=$1", {r[0]});
				mismatch = true;
				return; // Commit the failed attempt before returning an error.
			}
			record_security_event(tx, ctx.user_id, "alert_target.added", detail);
			tx.query("UPDATE login_alert_targets SET verified_at=now(),verification_digest=NULL,"
			         "verification_expires_at=NULL,degraded_at=NULL WHERE id=$1", {r[0]});
		}
		changed = true;
	});
	if (mismatch) throw AppError(401, "The code does not match");
	return Json{{remove ? "removed" : "verified", changed}};
}

Json device_session_list(CommandContext &ctx, const Json &) {
	Json out = Json::object();
	out["enabled"] = ctx.config.device_sessions_enabled;
	// currentDeviceId は今のセッションの authorization.deviceId (無ければキーごと出さない)。
	if (const auto session = ctx.sessions.get_session(ctx.session_id)) {
		if (session->authorization.is_object()) {
			const auto it = session->authorization.find("deviceId");
			if (it != session->authorization.end() && !it->is_null())
				out["currentDeviceId"] = *it;
		}
	}
	out["devices"] = browser_device::list(ctx.db, ctx.user_id);
	return out;
}

} // namespace

bool hq_test_account_deletion_enabled(const core::EnvSource& env) {
	if (env("CERNERE_HQ_TEST_ACCOUNT_DELETION") != std::optional<std::string>("true")) return false;
	if (env("LISTEN_HOST") != std::optional<std::string>("127.0.0.1")) return false;
	for (const char* key : {"CERNERE_ENV", "APP_ENV", "NODE_ENV"}) {
		const auto v = env(key);
		if (v == std::optional<std::string>("production") || v == std::optional<std::string>("prod")) return false;
	}
	// new URL(DATABASE_URL): protocol が postgres: / postgresql: で pathname が /cernere_test。
	const std::string url = env("DATABASE_URL").value_or("");
	std::string rest;
	if (lapilli::text::starts_with(url, "postgres://")) rest = url.substr(11);
	else if (lapilli::text::starts_with(url, "postgresql://")) rest = url.substr(13);
	else return false;
	const auto slash = rest.find('/');
	if (slash == std::string::npos) return false;
	std::string path = rest.substr(slash);
	path = path.substr(0, path.find_first_of("?#"));
	return path == "/cernere_test";
}

Json access_review_origin(const std::optional<std::string>& origin) {
	if (!origin || *origin == "venue" || *origin == "discord_vob") {
		return Json{{"registrationOrigin", origin ? Json(*origin) : Json(nullptr)}, {"exception", false}, {"defaultDecision", nullptr}};
	}
	return Json{{"registrationOrigin", "outside_venue"}, {"exception", true}, {"defaultDecision", "reject"}};
}

std::string ilike_contains_pattern(const std::string& query) {
	std::string out = "%";
	for (const char c : query) {
		if (c == '\\' || c == '%' || c == '_') out += '\\';
		out += c;
	}
	out += '%';
	return out;
}

void register_commands(Dispatcher& d) {
	d.declare_module("profile", "Unknown profile action", true);
	d.add("profile", "get", profile_get);
	d.add("profile", "set_display_name", profile_set_display_name);
	d.add("profile", "update", profile_update);
	d.add("profile", "update_privacy", profile_update_privacy);
	d.add("profile", "list_optouts", profile_list_optouts);
	d.add("profile", "optout", profile_optout);
	d.add("profile", "remove_optout", profile_remove_optout);

	d.declare_module("user", "Unknown user action", true);
	d.add("user", "delete_account", delete_account);
	d.add("user", "test_account_deletion", user_test_account_deletion);
	d.add("user", "get", user_get);
	d.add("user", "search", user_search);
	d.add("user", "get_profile", user_get_profile);

	d.declare_module("security_event", "Unknown security_event action", false);
	d.add("security_event", "list", security_event_list);

	d.declare_module("user_access", "Unknown user_access action", false);
	d.add("user_access", "decide", user_access_decide);
	d.add("user_access", "status", user_access_status);
	d.add("user_access", "apply", user_access_apply);
	d.add("user_access", "withdraw", user_access_withdraw);
	d.add("user_access", "list", user_access_list);

	d.declare_module("login_alert", "Unknown login_alert action", false);
	d.add("login_alert", "list", alert_list);
	d.add("login_alert", "remove", [](CommandContext &ctx, const Json &p) { return alert_change(ctx, p, true); });
	d.add("login_alert", "verify", [](CommandContext &ctx, const Json &p) { return alert_change(ctx, p, false); });
	d.declare_module("device_session", "Unknown device session action", false);
	d.add("device_session", "revoke", revoke_device);
	d.add("device_session", "revoke_all", revoke_all);
	d.add("device_session", "list", device_session_list);

	register_consent(d);
	signup::register_commands(d);
	recovery::register_commands(d);
	register_project_commands(d);
	mcp::register_mcp_commands(d);
	enterprise::register_admin_commands(d);
	connect::register_commands(d);
}

} // namespace cr::app

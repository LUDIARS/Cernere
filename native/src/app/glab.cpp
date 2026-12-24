// Domain: glab-membership
// @implements SPEC-GLAB-MEMBERSHIP-GITHUB
#include "app/glab.hpp"

#include <algorithm>
#include <set>

#include "app/command_util.hpp"
#include "app/dispatch.hpp"
#include "core/integer.hpp"
#include "core/jwt.hpp"
#include "core/rsa.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"

namespace cr::app::glab {

namespace {

using lapilli::text::ascii_lower;
using lapilli::url::encode_uri_component;

void ensure(int status, std::initializer_list<int> accepted, const std::string& what) {
	if (std::find(accepted.begin(), accepted.end(), status) == accepted.end()) {
		throw GithubError("GitHub " + what + " failed (" + std::to_string(status) + ")");
	}
}

std::string text_field(const Json& object, const char* key) {
	const auto* value = cmd::field(object, key);
	return value != nullptr && value->is_string() ? value->get<std::string>() : std::string();
}

void add_logins(const Json& rows, std::vector<std::string>& out) {
	if (!rows.is_array()) return;
	for (const auto& row : rows) {
		const auto* login = cmd::field(row, "login");
		if (login == nullptr || !login->is_string()) continue;
		auto name = login->get<std::string>();
		if (std::find(out.begin(), out.end(), name) == out.end()) out.push_back(std::move(name));
	}
}

AppError github_missing(const char* message) { return {503, message, "github_not_configured"}; }

// ── 記録 ────────────────────────────────────────────────────

struct Member {
	std::string user_id, display_name, org_role;
	std::optional<std::int64_t> github_id;
	std::optional<Membership> membership;
	std::optional<std::string> synced_at, sync_error;
};

std::vector<Member> list_members(io::Database& db, const std::string& organization, const std::string& user = {}) {
	io::PgParams params{organization};
	std::string where = "WHERE m.organization_id = $1";
	if (!user.empty()) {
		params.emplace_back(user);
		where += " AND m.user_id::text = $2";
	}
	const auto rows = db.query("SELECT u.id, u.display_name, m.role, u.github_id::text, g.status, " + cmd::iso("g.joined_at") + ", " + cmd::iso("g.alumni_at") + ", " +
	                               cmd::iso("g.github_synced_at") + ", g.github_sync_error FROM organization_members m JOIN users u ON u.id = m.user_id "
	                               "LEFT JOIN glab_memberships g ON g.organization_id = m.organization_id AND g.user_id = m.user_id " + where,
	                           params);
	std::vector<Member> out;
	for (const auto& r : rows.rows) {
		Member m{*r[0], r[1].value_or(""), *r[2], r[3] ? std::optional(core::require_integer<std::int64_t>(*r[3])) : std::nullopt, {}, r[7], r[8]};
		if (r[4]) m.membership = Membership{*r[4], *r[5], r[6]};
		out.push_back(std::move(m));
	}
	return out;
}

Json view(const Member& m) {
	return Json{{"userId", m.user_id},
	            {"displayName", m.display_name},
	            {"orgRole", m.org_role},
	            {"githubLinked", m.github_id.has_value()},
	            {"status", m.membership ? Json(m.membership->status) : Json(nullptr)},
	            {"joinedAt", m.membership ? Json(m.membership->joined_at) : Json(nullptr)},
	            {"alumniAt", m.membership ? cmd::nullable(m.membership->alumni_at) : Json(nullptr)},
	            {"githubSyncedAt", cmd::nullable(m.synced_at)},
	            {"githubSyncError", cmd::nullable(m.sync_error)}};
}

std::string target_user(const Json& p) {
	const auto id = text_field(p, "userId");
	if (id.size() != 36 || ascii_lower(id).find_first_not_of("0123456789abcdef-") != std::string::npos) throw AppError(400, "userId is required");
	return id;
}

// ── GitHub への反映 ─────────────────────────────────────────

/** 区分をチームに反映し、結果を記録に残す。失敗しても例外にしない。 */
Json sync(io::Database& db, const std::string& organization, GithubOrg* github, const std::string& user, const std::string& status,
          std::optional<std::int64_t> github_id) {
	const auto skipped = [](const char* reason) { return Json{{"kind", "skipped"}, {"reason", reason}}; };
	Json outcome;
	std::optional<std::string> error;
	if (github == nullptr) {
		outcome = skipped("github_not_configured");
	} else if (!github_id) {
		outcome = skipped("github_unlinked");
	} else {
		try {
			if (const auto login = github->login_for(*github_id)) {
				const auto& config = github->config();
				const bool student = status == "student";
				// 先に外す: OB にしたときに書き込みの権限が残る時間を作らない。
				github->remove_from_team(student ? config.alumni_team : config.student_team, *login);
				github->add_to_team(student ? config.student_team : config.alumni_team, *login);
				outcome = Json{{"kind", "synced"}, {"login", *login}};
			} else {
				outcome = skipped("github_user_missing");
			}
		} catch (const GithubError& e) {
			outcome = Json{{"kind", "failed"}, {"error", e.what()}};
		} catch (const std::exception&) {
			outcome = Json{{"kind", "failed"}, {"error", "GitHub could not be reached"}};
		}
	}
	if (outcome.at("kind") != "synced") error = outcome.value("reason", outcome.value("error", std::string()));
	db.query("UPDATE glab_memberships SET github_sync_error = $3, github_synced_at = CASE WHEN $3::text IS NULL THEN now() ELSE github_synced_at END "
	         "WHERE organization_id = $1 AND user_id = $2", {organization, user, error});
	return outcome;
}

// ── コマンド ────────────────────────────────────────────────

struct Access {
	const std::string& organization;
	std::string role;
};

Access require_manager(CommandContext& ctx) {
	if (!ctx.config.glab) throw AppError(503, "GLab membership is not configured", "glab_disabled");
	const auto& organization = ctx.config.glab->organization_id;
	if (is_effective_admin(ctx.db, ctx.user_id)) return {organization, "system_admin"};
	const auto rows = ctx.db.query("SELECT role FROM organization_members WHERE organization_id = $1 AND user_id = $2", {organization, ctx.user_id});
	const std::string role = rows.empty() ? "" : *rows.rows[0][0];
	if (role != "owner" && role != "admin" && role != "maintainer" && role != "leader") throw AppError(403, "GLab leader or above is required");
	return {organization, role};
}

Json change(CommandContext& ctx, const Json& p, const std::string& action, Runtime& runtime) {
	const auto access = require_manager(ctx);
	const auto user = target_user(p);
	if (user == ctx.user_id) throw AppError(403, "You cannot change your own GLab status");
	Membership next;
	std::optional<std::int64_t> github_id;
	ctx.db.transaction([&](io::Database& tx) {
		// 同じ人の区分の変更を 1 つずつにする。鍵を待つ文は、待つ前の記録を読んでしまうので、読むのは鍵を取った後の別の文で行う。
		tx.query("SELECT 1 FROM organization_members WHERE organization_id = $1 AND user_id::text = $2 FOR UPDATE", {access.organization, user});
		const auto found = list_members(tx, access.organization, user);
		if (found.empty()) throw AppError(404, "Not a member of the GLab organization");
		next = transition(found[0].membership, action, core::to_iso8601(core::now_ms()));
		github_id = found[0].github_id;
		tx.query("INSERT INTO glab_memberships (organization_id, user_id, status, joined_at, alumni_at, updated_by, updated_at) VALUES ($1, $2, $3, $4, $5, $6, now()) "
		         "ON CONFLICT (organization_id, user_id) DO UPDATE SET status = EXCLUDED.status, joined_at = EXCLUDED.joined_at, alumni_at = EXCLUDED.alumni_at, "
		         "updated_by = EXCLUDED.updated_by, updated_at = EXCLUDED.updated_at",
		         {access.organization, user, next.status, next.joined_at, next.alumni_at, ctx.user_id});
	});
	return Json{{"status", next.status}, {"github", sync(ctx.db, access.organization, runtime.github.get(), user, next.status, github_id)}};
}

} // namespace

// ── GitHub の口 ─────────────────────────────────────────────

std::string app_jwt(const std::string& app_id, const std::string& private_key_pem, std::int64_t now_seconds) {
	const auto encode = [](const Json& value) { return lapilli::crypto::base64url_encode(lapilli::json::stringify(value)); };
	const auto signed_part = encode(Json{{"alg", "RS256"}, {"typ", "JWT"}}) + "." + encode(Json{{"iat", now_seconds - 60}, {"exp", now_seconds + 540}, {"iss", app_id}});
	return signed_part + "." + lapilli::crypto::base64url_encode(core::rsa::Key::private_from_pem(private_key_pem).sign_sha256(signed_part));
}

std::string GithubOrg::installation_token() {
	const std::lock_guard lock(mutex_);
	const auto now = core::now_ms();
	if (!token_.empty() && token_expires_ - 60'000 > now) return token_;
	std::string jwt;
	try {
		jwt = app_jwt(config_.app_id, config_.private_key_pem, now / 1000);
	} catch (const core::rsa::RsaError&) {
		throw GithubError("GitHub App private key is not usable");
	}
	OutboundRequest request;
	request.method = "POST";
	request.url = "https://api.github.com/app/installations/" + config_.installation_id + "/access_tokens";
	request.headers = {{"Authorization", "Bearer " + jwt}, {"Accept", "application/vnd.github+json"}, {"X-GitHub-Api-Version", "2022-11-28"}};
	const auto res = fetch_(request);
	if (!res.ok()) throw GithubError("GitHub App installation token failed (" + std::to_string(res.status) + ")");
	const auto body = res.json().value_or(Json());
	auto token = text_field(body, "token");
	if (token.empty()) throw GithubError("GitHub App installation token missing");
	const auto expires = text_field(body, "expires_at");
	token_ = std::move(token);
	// 読めない期限なら使い回さない。
	token_expires_ = expires.empty() ? now + 30 * 60'000 : core::parse_iso8601(expires).value_or(0);
	return token_;
}

OutboundResponse GithubOrg::request(const std::string& method, const std::string& path, const Json* body) {
	OutboundRequest request;
	request.method = method;
	request.url = "https://api.github.com" + path;
	request.headers = {{"Authorization", "Bearer " + installation_token()}, {"Accept", "application/vnd.github+json"}, {"X-GitHub-Api-Version", "2022-11-28"}};
	if (body != nullptr) {
		request.headers.emplace_back("Content-Type", "application/json");
		request.body = lapilli::json::stringify(*body);
	}
	return fetch_(request);
}

std::string GithubOrg::team_path(const std::string& team) const { return "/orgs/" + encode_uri_component(config_.org) + "/teams/" + encode_uri_component(team); }

std::optional<std::string> GithubOrg::login_for(std::int64_t github_id) {
	const auto res = request("GET", "/user/" + std::to_string(github_id));
	if (res.status == 404) return std::nullopt;
	ensure(res.status, {200}, "user lookup");
	auto login = text_field(res.json().value_or(Json()), "login");
	return login.empty() ? std::nullopt : std::optional(std::move(login));
}

void GithubOrg::add_to_team(const std::string& team, const std::string& login) {
	const Json role{{"role", "member"}};
	ensure(request("PUT", team_path(team) + "/memberships/" + encode_uri_component(login), &role).status, {200}, "team add");
}

void GithubOrg::remove_from_team(const std::string& team, const std::string& login) {
	ensure(request("DELETE", team_path(team) + "/memberships/" + encode_uri_component(login)).status, {204, 404}, "team remove");
}

std::vector<std::string> GithubOrg::team_members(const std::string& team) {
	std::vector<std::string> logins;
	for (int page = 1; page <= 20; ++page) {
		const auto res = request("GET", team_path(team) + "/members?per_page=100&page=" + std::to_string(page));
		ensure(res.status, {200}, "team members");
		const auto rows = res.json().value_or(Json());
		add_logins(rows, logins);
		if (!rows.is_array() || rows.size() < 100) break;
	}
	const auto invites = request("GET", team_path(team) + "/invitations?per_page=100");
	if (invites.status == 200) add_logins(invites.json().value_or(Json()), logins);
	return logins;
}

void GithubOrg::grant_team_repo(const std::string& team, const std::string& full_name, const std::string& permission) {
	const auto parts = lapilli::text::split(full_name, '/');
	if (parts.size() < 2 || parts[0].empty() || parts[1].empty()) throw GithubError("Invalid repository name");
	const Json body{{"permission", permission}};
	ensure(request("PUT", team_path(team) + "/repos/" + encode_uri_component(parts[0]) + "/" + encode_uri_component(parts[1]), &body).status, {204}, "team repo grant");
}

void GithubOrg::apply_org_settings() {
	const Json settings{{"default_repository_permission", "none"},
	                    {"members_can_create_repositories", true},
	                    {"members_can_create_private_repositories", true},
	                    {"members_can_create_public_repositories", false},
	                    {"members_can_create_internal_repositories", false}};
	ensure(request("PATCH", "/orgs/" + encode_uri_component(config_.org), &settings).status, {200}, "org settings");
}

// ── 規則 ────────────────────────────────────────────────────

Membership transition(const std::optional<Membership>& current, const std::string& action, const std::string& now) {
	const auto refuse = [](const char* reason) { return AppError(409, reason, "glab_transition_invalid"); };
	if (action == "join") {
		if (current) throw refuse("Already recorded as a GLab member");
		return {"student", now, std::nullopt};
	}
	if (action == "graduate") {
		if (!current) throw refuse("Record the GLab join first");
		if (current->status == "alumni") throw refuse("Already an alumnus");
		return {"alumni", current->joined_at, now};
	}
	if (!current || current->status != "alumni") throw refuse("Only an alumnus can be restored");
	return {"student", current->joined_at, std::nullopt};
}

Json reconcile(const std::vector<Recorded>& records, const std::vector<std::string>& student_team, const std::vector<std::string>& alumni_team) {
	const auto lowered = [](const std::vector<std::string>& logins) {
		std::set<std::string> out;
		for (const auto& login : logins) out.insert(ascii_lower(login));
		return out;
	};
	const auto students = lowered(student_team), alumni = lowered(alumni_team);
	std::set<std::string> known;
	Json out = Json::array();
	const auto push = [&out](const char* kind, const Recorded* r, const std::optional<std::string>& login) {
		out.push_back(Json{{"kind", kind}, {"userId", r ? Json(r->user_id) : Json(nullptr)}, {"displayName", r ? Json(r->display_name) : Json(nullptr)}, {"githubLogin", cmd::nullable(login)}});
	};
	for (const auto& r : records) {
		if (!r.github_login) {
			push("unlinked", &r, std::nullopt);
			continue;
		}
		const auto login = ascii_lower(*r.github_login);
		known.insert(login);
		if (r.status == "student") {
			if (!students.contains(login)) push("student_missing", &r, r.github_login);
			if (alumni.contains(login)) push("student_in_alumni_team", &r, r.github_login);
		} else {
			if (students.contains(login)) push("alumni_in_student_team", &r, r.github_login);
			if (!alumni.contains(login)) push("alumni_missing", &r, r.github_login);
		}
	}
	std::set<std::string> seen;
	for (const auto* team : {&student_team, &alumni_team}) {
		for (const auto& login : *team) {
			if (seen.insert(login).second && !known.contains(ascii_lower(login))) push("unknown_member", nullptr, login);
		}
	}
	return out;
}

// ── webhook ─────────────────────────────────────────────────

bool verify_webhook_signature(const std::string& secret, const std::string& body, const std::string& header) {
	return lapilli::crypto::constant_time_equal(header, "sha256=" + lapilli::crypto::hmac_sha256_hex(secret, body));
}

Json webhook(io::Database& db, const Config& config, Runtime* runtime, const std::string& signature, const std::string& event, const std::string& body) {
	if (runtime == nullptr || !runtime->github || !config.glab) throw github_missing("GLab GitHub is not configured");
	auto& github = *runtime->github;
	if (!verify_webhook_signature(github.config().webhook_secret, body, signature)) throw AppError(401, "invalid webhook signature");
	const auto payload = lapilli::json::try_parse(body);
	if (!payload) throw AppError(400, "Invalid JSON");
	const auto ignored = [](const char* reason) { return Json{{"handled", false}, {"reason", reason}}; };
	if (event == "ping") return ignored("ping");
	if (event != "repository") return ignored("ignored_event");
	if (text_field(*payload, "action") != "created") return ignored("ignored_action");
	const auto* repository = cmd::field(*payload, "repository");
	const auto* owner = repository == nullptr ? nullptr : cmd::field(*repository, "owner");
	const auto full_name = repository == nullptr ? "" : text_field(*repository, "full_name");
	// 他の組織のリポジトリには触らない。
	if (full_name.empty() || owner == nullptr || ascii_lower(text_field(*owner, "login")) != ascii_lower(github.config().org)) return ignored("other_owner");
	const auto* sender = cmd::field(*payload, "sender");
	const auto* sender_id = sender == nullptr ? nullptr : cmd::field(*sender, "id");
	io::PgValue creator_id, creator, status;
	if (sender_id != nullptr && core::jwt::is_js_safe_integer(*sender_id)) {
		creator_id = std::to_string(static_cast<std::int64_t>(lapilli::json::js_number_value(*sender_id)));
		const auto rows = db.query("SELECT u.id, g.status FROM users u JOIN glab_memberships g ON g.user_id = u.id AND g.organization_id = $1 WHERE u.github_id = $2::bigint LIMIT 1",
		                           {config.glab->organization_id, creator_id});
		if (!rows.empty()) {
			creator = rows.rows[0][0];
			status = rows.rows[0][1];
		}
	}
	// OB や不明な人が作ったものには付けない (作った本人が決める)。
	const bool grant = status == "student";
	if (grant) {
		github.grant_team_repo(github.config().student_team, full_name, "push");
		github.grant_team_repo(github.config().alumni_team, full_name, "pull");
	}
	db.query("INSERT INTO glab_github_repos (repo_full_name, creator_github_id, creator_user_id, creator_status, granted_at) "
	         "VALUES ($1, $2::bigint, $3, $4, CASE WHEN $5::boolean THEN now() END) ON CONFLICT DO NOTHING",
	         {full_name, creator_id, creator, status, std::string(grant ? "true" : "false")});
	return Json{{"handled", true}, {"granted", grant ? 2 : 0}};
}

void register_commands(Dispatcher& d, Runtime& runtime) {
	d.declare_module("glab_membership", "Unknown glab_membership action", true);
	d.add("glab_membership", "list", [&runtime](CommandContext& ctx, const Json&) {
		const auto access = require_manager(ctx);
		Json members = Json::array();
		for (const auto& m : list_members(ctx.db, access.organization)) members.push_back(view(m));
		return Json{{"organizationId", access.organization}, {"githubConfigured", runtime.github != nullptr}, {"members", std::move(members)}};
	});
	for (const std::string action : {"join", "graduate", "restore_student"}) {
		d.add("glab_membership", action, [&runtime, action](CommandContext& ctx, const Json& p) { return change(ctx, p, action, runtime); });
	}
	d.add("glab_membership", "sync", [&runtime](CommandContext& ctx, const Json& p) {
		const auto access = require_manager(ctx);
		const auto user = target_user(p);
		const auto found = list_members(ctx.db, access.organization, user);
		if (found.empty() || !found[0].membership) throw AppError(404, "No GLab membership record");
		return Json{{"github", sync(ctx.db, access.organization, runtime.github.get(), user, found[0].membership->status, found[0].github_id)}};
	});
	d.add("glab_membership", "reconcile", [&runtime](CommandContext& ctx, const Json&) {
		const auto access = require_manager(ctx);
		if (!runtime.github) throw github_missing("GitHub is not configured");
		std::vector<Recorded> records;
		for (const auto& m : list_members(ctx.db, access.organization)) {
			if (m.membership) records.push_back({m.user_id, m.display_name, m.membership->status, m.github_id ? runtime.github->login_for(*m.github_id) : std::nullopt});
		}
		const auto& config = runtime.github->config();
		return Json{{"discrepancies", reconcile(records, runtime.github->team_members(config.student_team), runtime.github->team_members(config.alumni_team))}};
	});
	d.add("glab_membership", "apply_org_settings", [&runtime](CommandContext& ctx, const Json&) {
		if (require_manager(ctx).role != "system_admin") throw AppError(403, "System admin required");
		if (!runtime.github) throw github_missing("GitHub is not configured");
		runtime.github->apply_org_settings();
		return Json{{"ok", true}};
	});
}

} // namespace cr::app::glab

// Domain: glab-membership
// @implements SPEC-GLAB-MEMBERSHIP-GITHUB
#include "app/glab_chain.hpp"

#include <algorithm>
#include <tuple>
#include <utility>

#include "app/glab_reflect.hpp"

namespace cr::app::glab {

namespace {

// 台帳の番号。記録に残るので、一度決めたら使い回さない。
enum : std::uint16_t {
	join_operation = 0x1001,
	graduate_operation,
	restore_student_operation,
	sync_operation,
	reconcile_operation,
	apply_org_settings_operation,
};

constexpr std::int64_t reflect_timeout_ms = 120'000, reconcile_timeout_ms = 600'000, settings_timeout_ms = 30'000, settings_retain_ms = 600'000;
constexpr std::size_t logins_per_batch = 50, max_batches = 8;

chain::Definition definition(std::uint16_t number, const char* root, const std::string& path, const std::string& action, std::int64_t timeout_ms) {
	chain::Definition out;
	out.operation.operation = number;
	out.operation.root_name = root;
	out.operation.timeout_ms = timeout_ms;
	out.operation.durable = true;
	out.path = "/api/glab-membership/" + path;
	out.module = "glab_membership";
	out.action = action;
	return out;
}

GithubOrg& require_github(Runtime& runtime) {
	if (!runtime.github) throw AppError(503, "GitHub is not configured", "github_not_configured");
	return *runtime.github;
}

/** 区分を変える 3 つと、反映のやり直し。action が空なら sync。 */
chain::Definition reflection(std::uint16_t number, const std::string& path, const std::string& action, Runtime& runtime) {
	auto out = definition(number, "glab-membership-sync", path, action.empty() ? "sync" : action, reflect_timeout_ms);
	out.operation.required_units = 4;
	out.operation.required_depth = 2;
	out.prepare = [&runtime, action](CommandContext& ctx, const Json& fields) {
		const auto access = require_manager(ctx);
		Change change{access.organization, action.empty() ? target_user(fields) : other_user(ctx, fields), action, ctx.user_id};
		chain::Job job;
		job.alone = "glab-membership:" + change.user;
		job.work = [&db = ctx.db, &runtime, change = std::move(change)](core::Steps& steps) {
			auto done = reflect(db, runtime.github.get(), change, steps);
			if (change.action.empty()) done.erase("status"); // 区分は変えていない
			return done;
		};
		return job;
	};
	return out;
}

/** 1 つの段の中で GitHub を呼ぶ。止められたら途中でやめ、失敗は理由を付けて投げ直す。 */
template <class Call>
void github_step(core::Steps& steps, const std::string& step, const Call& call) {
	steps.begin(step);
	try {
		steps.done(step, call(), core::StepEffect::none);
	} catch (const core::StepStopped&) {
		steps.stopped(step, core::StepEffect::none);
		throw;
	} catch (const std::exception& error) {
		steps.failed(step, github_failure(error, false));
		throw;
	}
}

/** GitHub から読んだもの。並べて進む段が、それぞれ別の所に書く。 */
struct GithubView {
	std::vector<Recorded> records;
	std::vector<std::string> student_team, alumni_team;
};

/** 記録とチームを比べる仕事。GitHub の番号のある人だけを、50 人ずつに分けて引く。 */
class Reconciliation {
public:
	Reconciliation(io::Database& db, GithubOrg& github, WorkPool& pool, std::string organization)
	    : db_(db), github_(github), pool_(pool), organization_(std::move(organization)) {}

	Json run(core::Steps& steps) const {
		core::StepSequence stages(steps, steps.root(), {"records", "github", "compare"});
		stages.next();
		std::vector<Member> members;
		try {
			for (auto& member : list_members(db_, organization_)) {
				if (member.membership) members.push_back(std::move(member));
			}
		} catch (const std::exception&) {
			stages.fail({"database-failed", true});
			throw;
		}
		stages.next(Json{{"members", members.size()}});
		GithubView view;
		try {
			view = read_github(members, steps, stages.unit());
		} catch (const std::exception&) {
			stages.finish(); // 理由は中の段が持つ
			throw;
		}
		stages.next();
		auto discrepancies = reconcile(view.records, view.student_team, view.alumni_team);
		stages.finish();
		return Json{{"discrepancies", std::move(discrepancies)}};
	}

private:
	[[nodiscard]] GithubView read_github(const std::vector<Member>& members, core::Steps& steps, const std::string& parent) const {
		const auto token = steps.add(parent, {.name = "token"});
		const auto read = steps.add(parent, {.name = "read", .after = token});
		github_step(steps, token, [this]() -> std::optional<Json> {
			github_.authenticate();
			return std::nullopt;
		});
		steps.begin(read);
		try {
			auto view = read_all(members, steps, read);
			steps.done(read, std::nullopt, core::StepEffect::none);
			return view;
		} catch (const std::exception&) {
			steps.done(read, std::nullopt, core::StepEffect::none);
			throw;
		}
	}

	[[nodiscard]] GithubView read_all(const std::vector<Member>& members, core::Steps& steps, const std::string& parent) const {
		GithubView view;
		std::vector<std::size_t> linked; // GitHub の番号のある人の位置
		for (const auto& member : members) {
			if (member.github_id) linked.push_back(view.records.size());
			view.records.push_back({member.user_id, member.display_name, member.membership.value().status, std::nullopt});
		}
		const auto logins = steps.add(parent, {.name = "logins"});
		steps.begin(logins);
		if (linked.size() > logins_per_batch * max_batches) {
			steps.failed(logins, {"unit-limit"});
			throw GithubError("Too many GLab members to compare at once");
		}
		const auto student_step = steps.add(parent, {.name = "student-team"}), alumni_step = steps.add(parent, {.name = "alumni-team"});
		std::vector<std::function<void()>> jobs;
		for (std::size_t start = 0; start < linked.size(); start += logins_per_batch) {
			const std::vector<std::size_t> batch(linked.begin() + static_cast<std::ptrdiff_t>(start),
			                                     linked.begin() + static_cast<std::ptrdiff_t>(std::min(start + logins_per_batch, linked.size())));
			const auto step = steps.add(logins, {.name = "login-batch", .key = std::to_string(jobs.size() + 1)});
			jobs.emplace_back([this, &steps, &members, &view, batch, step] { github_step(steps, step, [&] { return find_logins(steps, members, batch, view.records); }); });
		}
		const auto& config = github_.config();
		for (const auto& [step, team, into] : {std::tuple{student_step, config.student_team, &view.student_team}, {alumni_step, config.alumni_team, &view.alumni_team}}) {
			jobs.emplace_back([this, &steps, step, team, into] {
				github_step(steps, step, [&]() -> std::optional<Json> {
					*into = github_.team_members(team);
					return Json{{"members", into->size()}};
				});
			});
		}
		try {
			pool_.run_all(jobs, jobs.size());
		} catch (const std::exception&) {
			steps.done(logins, std::nullopt, core::StepEffect::none); // 自分の分は無い。失敗した束から伝わる
			throw;
		}
		steps.done(logins, std::nullopt, core::StepEffect::none);
		return view;
	}

	[[nodiscard]] std::optional<Json> find_logins(const core::Steps& steps, const std::vector<Member>& members, const std::vector<std::size_t>& batch, std::vector<Recorded>& records) const {
		std::size_t resolved = 0;
		for (const auto index : batch) {
			if (steps.stopping()) throw core::StepStopped();
			records.at(index).github_login = github_.login_for(members.at(index).github_id.value());
			if (records.at(index).github_login) ++resolved;
		}
		return Json{{"resolved", resolved}};
	}

	io::Database& db_;
	GithubOrg& github_;
	WorkPool& pool_;
	std::string organization_;
};

chain::Definition reconciliation(chain::Service& chains, Runtime& runtime) {
	auto out = definition(reconcile_operation, "glab-membership-reconcile", "reconcile", "reconcile", reconcile_timeout_ms);
	out.operation.durable = false; // 読むだけなので、消えたらやり直せばよい
	out.operation.read_only = true;
	out.operation.cancellable = true;
	out.operation.required_units = 9;
	out.operation.required_depth = 4;
	out.prepare = [&chains, &runtime](CommandContext& ctx, const Json&) {
		const auto access = require_manager(ctx);
		auto& github = require_github(runtime);
		return chain::Job{[work = Reconciliation(ctx.db, github, chains.pool(), access.organization)](core::Steps& steps) { return work.run(steps); }, "glab-membership-reconcile"};
	};
	return out;
}

chain::Definition org_settings(Runtime& runtime) {
	auto out = definition(apply_org_settings_operation, "glab-org-settings", "apply-org-settings", "apply_org_settings", settings_timeout_ms);
	out.operation.retain_ms = settings_retain_ms;
	out.operation.required_units = 3;
	out.operation.required_depth = 2;
	out.prepare = [&runtime](CommandContext& ctx, const Json&) {
		if (require_manager(ctx).role != "system_admin") throw AppError(403, "System admin required");
		auto& github = require_github(runtime);
		return chain::Job{[&github](core::Steps& steps) {
			                  core::StepSequence stages(steps, steps.root(), {"token", "patch"});
			                  try {
				                  stages.next();
				                  github.authenticate();
				                  stages.next();
				                  github.apply_org_settings();
				                  stages.finish(std::nullopt, core::StepEffect::committed);
			                  } catch (const std::exception& error) {
				                  stages.fail(github_failure(error, stages.current() == "patch"));
				                  throw;
			                  }
			                  return Json{{"ok", true}};
		                  },
		                  "glab-org-settings"};
	};
	return out;
}

} // namespace

void register_chains(chain::Service& chains, Runtime& runtime) {
	chains.add(reflection(join_operation, "join", "join", runtime));
	chains.add(reflection(graduate_operation, "graduate", "graduate", runtime));
	chains.add(reflection(restore_student_operation, "restore-student", "restore_student", runtime));
	chains.add(reflection(sync_operation, "sync", {}, runtime));
	chains.add(reconciliation(chains, runtime));
	chains.add(org_settings(runtime));
}

} // namespace cr::app::glab

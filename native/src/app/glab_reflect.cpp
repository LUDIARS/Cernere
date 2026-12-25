// Domain: glab-membership
// @implements SPEC-GLAB-MEMBERSHIP-GITHUB
#include "app/glab_reflect.hpp"

namespace cr::app::glab {

namespace {

Json skipped(const char* reason) { return Json{{"kind", "skipped"}, {"reason", reason}}; }

/** 今の段を、止められたか失敗したかで終える。 */
void end_github_stage(core::StepSequence& stages, const std::exception& error, bool changes) {
	if (dynamic_cast<const core::StepStopped*>(&error) != nullptr) {
		stages.stop(core::StepEffect::none);
	} else {
		stages.fail(github_failure(error, changes));
	}
}

/** 前のチームから外し、今のチームに入れる。先に外す: OB にしたときに書き込みの権限が残る時間を作らない。 */
void move_team(GithubOrg& github, const std::string& status, const std::string& login, core::Steps& steps, const std::string& parent) {
	const auto& config = github.config();
	const bool student = status == "student";
	core::StepSequence stages(steps, parent, {"leave", "enter"});
	try {
		stages.next();
		github.remove_from_team(student ? config.alumni_team : config.student_team, login);
		stages.next(std::nullopt, core::StepEffect::committed);
		github.add_to_team(student ? config.student_team : config.alumni_team, login);
		stages.finish(std::nullopt, core::StepEffect::committed);
	} catch (const std::exception& error) {
		end_github_stage(stages, error, true);
		throw;
	}
}

/** 番号から今の login を引く。 */
std::optional<std::string> find_login(GithubOrg& github, std::int64_t github_id, core::Steps& steps, const std::string& parent) {
	core::StepSequence stages(steps, parent, {"token", "login"});
	try {
		stages.next();
		github.authenticate();
		stages.next();
		auto login = github.login_for(github_id);
		stages.finish(Json{{"login", login ? Json(*login) : Json(nullptr)}});
		return login;
	} catch (const std::exception& error) {
		end_github_stage(stages, error, false);
		throw;
	}
}

/** 反映の結果。止められたときだけ例外 (StepStopped)。 */
Json reflect_on_github(GithubOrg* github, const Member& member, core::Steps& steps, const std::string& parent) {
	if (github == nullptr) return skipped("github_not_configured");
	if (!member.github_id) return skipped("github_unlinked");
	try {
		const auto login = find_login(*github, *member.github_id, steps, parent);
		if (!login) return skipped("github_user_missing");
		move_team(*github, member.membership.value().status, *login, steps, parent);
		return Json{{"kind", "synced"}, {"login", *login}};
	} catch (const core::StepStopped&) {
		throw;
	} catch (const GithubError& error) {
		return Json{{"kind", "failed"}, {"error", error.what()}};
	} catch (const std::exception&) {
		return Json{{"kind", "failed"}, {"error", "GitHub could not be reached"}};
	}
}

/** 反映できなかった理由。できていれば無い。 */
std::optional<std::string> reason_of(const Json& outcome) {
	if (outcome.at("kind") == "synced") return std::nullopt;
	return outcome.value("reason", outcome.value("error", std::string()));
}

std::string add_after(core::Steps& steps, const char* name, const std::string& after, bool required) {
	return steps.add(steps.root(), {.name = name, .after = after, .required = required});
}

Member recorded(io::Database& db, const Change& change, core::Steps& steps, const std::string& step) {
	steps.begin(step);
	try {
		auto member = record_change(db, change);
		steps.done(step, Json{{"status", member.membership.value().status}}, change.action.empty() ? core::StepEffect::none : core::StepEffect::committed);
		return member;
	} catch (const AppError& error) {
		steps.failed(step, {error.status() == 409 ? "transition-invalid" : "not-member"});
		throw;
	} catch (const std::exception&) {
		steps.failed(step, {"database-failed", true, core::StepEffect::unknown}); // 確定の答えが届かなければ、入ったかどうかは分からない
		throw;
	}
}

} // namespace

core::StepFailure github_failure(const std::exception& error, bool changes) {
	if (dynamic_cast<const GithubError*>(&error) != nullptr) return {"refused", true, core::StepEffect::none};
	return {"unreachable", true, changes ? core::StepEffect::unknown : core::StepEffect::none};
}

Json reflect(io::Database& db, GithubOrg* github, const Change& change, core::Steps& steps) {
	const auto record = add_after(steps, "record", {}, true);
	const auto reflection = add_after(steps, "github", record, false); // 失敗しても、理由を記録に残すところまで進む
	const auto note = add_after(steps, "note", reflection, true);
	const auto member = recorded(db, change, steps, record);
	Json outcome;
	try {
		steps.begin(reflection);
		outcome = reflect_on_github(github, member, steps, reflection);
		// 中の段が失敗していれば、この段もそこから失敗になる。
		steps.done(reflection, std::nullopt, outcome.at("kind") == "synced" ? core::StepEffect::committed : core::StepEffect::none);
		steps.begin(note);
	} catch (const core::StepStopped&) {
		// チームから外したところで止まっていることがある。やり直しが要ることを、一覧に出るように残す。
		record_sync(db, change, outcome.is_null() ? "The GitHub sync was stopped" : reason_of(outcome));
		steps.stopped(reflection, core::StepEffect::none);
		throw;
	}
	try {
		record_sync(db, change, reason_of(outcome));
	} catch (const std::exception&) {
		steps.failed(note, {"database-failed", true, core::StepEffect::unknown});
		throw;
	}
	steps.done(note, Json{{"github", outcome}}, core::StepEffect::committed);
	return Json{{"status", member.membership.value().status}, {"github", std::move(outcome)}};
}

} // namespace cr::app::glab

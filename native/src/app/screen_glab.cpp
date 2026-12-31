// Domain: web-frontend
// @spec GLab の在籍と GitHub 組織
// 組織の画面に足す「GLab の在籍」。設定した GLab の組織で、扱える人にだけ出す。可否は glab_membership の操作が決める。
#include <array>
#include <utility>

#include "app/screen_desk.hpp"

namespace cr::app::screens {

namespace {

using Names = std::pair<std::string_view, std::string_view>;

template <std::size_t N> std::string_view named(const std::array<Names, N>& names, std::string_view key) {
	for (const auto& [value, label] : names) {
		if (value == key) return label;
	}
	return key;
}

constexpr std::array<Names, 3> sync_failures{{{"github_not_configured", "GitHub 連携が未設定"}, {"github_unlinked", "GitHub 未連携"}, {"github_user_missing", "GitHub アカウントが見つからない"}}};
constexpr std::array<Names, 6> mismatches{{{"alumni_in_student_team", "OB なのに在校生チームにいる"},
                                           {"student_missing", "在校生なのに在校生チームにいない"},
                                           {"alumni_missing", "OB なのに OB チームにいない"},
                                           {"student_in_alumni_team", "在校生なのに OB チームにいる"},
                                           {"unknown_member", "チームにいるが Cernere の記録に無い"},
                                           {"unlinked", "記録はあるが GitHub 未連携"}}};
constexpr std::array<Names, 3> records{{{"glab-join", "入会を記録しました。"}, {"glab-graduate", "OB にしました。"}, {"glab-restore_student", "在校生に戻しました。"}}};

Html github_state(const Json& member) {
	if (!truth(member, "githubLinked")) return html("GitHub 未連携");
	if (const auto failure = text(member, "githubSyncError"); !failure.empty()) return html("GitHub に反映できていません: {}", named(sync_failures, failure));
	if (const auto synced = text(member, "githubSyncedAt"); !synced.empty()) return html("GitHub に反映済み ({})", when(synced));
	return text(member, "status").empty() ? Html() : html("GitHub に未反映");
}

/** 自分の区分は変えられない。 */
Html controls(const Json& member, bool own) {
	if (own) return {};
	const auto status = text(member, "status");
	if (status.empty()) return html(R"(<button class="primary" name="do" value="glab-join">入会を記録</button>)");
	return html(R"({}<button name="do" value="glab-sync">GitHub に反映</button>)",
	            status == "student" ? html(R"(<button name="do" value="glab-graduate" data-confirm="{} さんを OB にしますか？">OB にする</button>)", text(member, "displayName"))
	                                : html(R"(<button name="do" value="glab-restore_student">在校生に戻す (訂正)</button>)"));
}

Html row(const Json& member, const std::string& me) {
	const auto status = text(member, "status"), joined = text(member, "joinedAt"), left = text(member, "alumniAt");
	return html(R"(<form class="card row" data-form><div><strong>{}</strong><p class="note">{}{}{}</p></div><input type="hidden" name="userId" value="{}"><span class="badge blue">{}</span>{}</form>)",
	            text(member, "displayName"), joined.empty() ? Html() : html("入会 {} / ", when(joined)), left.empty() ? Html() : html("OB {} / ", when(left)), github_state(member),
	            text(member, "userId"), status == "student" ? "在校生" : status == "alumni" ? "OB" : "未記録", controls(member, text(member, "userId") == me));
}

} // namespace

bool act_on_glab(Desk& desk, const std::string& operation) {
	if (!operation.starts_with("glab-")) return false;
	const auto action = operation.substr(5);
	const Json who{{"userId", desk.field("userId")}};
	try {
		if (action == "reconcile") {
			const Json answer = desk.ask("glab_membership", action);
			Html found;
			for (const auto& entry : answer.at("discrepancies")) {
				const auto login = text(entry, "githubLogin");
				found += html("<li>{}: {}{}</li>", named(mismatches, text(entry, "kind")), text(entry, "displayName"), login.empty() ? "" : " (@" + login + ")");
			}
			if (found.empty()) desk.say("GitHub との食い違いはありません。");
			else desk.made = html(R"(<section class="panel"><h2>GitHub との食い違い</h2><ul>{}</ul></section>)", found);
		} else if (action == "sync") {
			const Json answer = desk.ask("glab_membership", action, who);
			desk.say("GitHub への反映を試しました。結果は一覧に出ています。");
		} else if (action == "apply_org_settings") {
			desk.ask("glab_membership", action);
			desk.say("GitHub の組織の設定を反映しました。");
		} else if (named(records, operation) != operation) {
			desk.ask("glab_membership", action, who);
			desk.say(std::string(named(records, operation)));
		} else {
			unknown_operation();
		}
	} catch (const AppError& refused) {
		if (refused.status() == 409) throw AppError(409, "今の区分では、この操作はできません。");
		if (refused.status() == 404) throw AppError(404, "この人は組織にいないか、在籍の記録がありません。");
		throw;
	}
	return true;
}

Html glab_members(Desk& desk, const std::string& organization) {
	Json view;
	try {
		view = desk.ask("glab_membership", "list");
	} catch (const AppError& refused) {
		// GLab を設定していないか、扱えない人。
		if (refused.status() == 403 || refused.status() == 503) return {};
		throw;
	}
	if (text(view, "organizationId") != organization) return {};
	Html rows;
	for (const auto& member : view.at("members")) rows += row(member, desk.member().id);
	const bool connected = truth(view, "githubConfigured");
	Html github;
	if (connected) {
		github = html(R"(<form class="actions" data-form><button name="do" value="glab-reconcile">GitHub と照合する</button>{}</form>)",
		              desk.member().admin ? html(R"(<button name="do" value="glab-apply_org_settings" data-confirm="GitHub の組織の設定を、private だけにしますか？">組織の設定を反映 (private のみ)</button>)") : Html());
	}
	return html(R"(<section class="panel"><h2>GLab の在籍と GitHub</h2><p class="note">入会と OB への切り替えを記録し、GitHub の在校生チームと OB チームに反映します。本人は自分の区分を変えられません。{}</p>{}{}</section>)",
	            connected ? "" : " GitHub 連携は未設定のため、記録だけを行います。", rows, github);
}

} // namespace cr::app::screens

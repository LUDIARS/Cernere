// Domain: glab-membership
// GLab の在籍と GitHub 連携の、DB に触れない部分。正解は Node 版の値 (tests/glab_samples.mjs)。

#include "app/glab.hpp"
#include "core/rsa.hpp"
#include "core/time.hpp"
#include "external_fixture.hpp"
#include "glab_samples.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/test/check.hpp"

using namespace cr;
using test::Json;

namespace {

const Json& data() {
	static const Json parsed = lapilli::json::parse(glab_samples);
	return parsed;
}
std::string dump(const Json& value) { return lapilli::json::stringify(value); }
std::optional<std::string> maybe(const Json& value) { return value.is_null() ? std::nullopt : std::optional(value.get<std::string>()); }
Json nullable(const std::optional<std::string>& value) { return value ? Json(*value) : Json(nullptr); }

const core::rsa::Key& key() {
	static const auto k = core::rsa::Key::generate();
	return k;
}
app::GlabConfig::Github github_config() { return {"glab org", "123", "456", key().private_pem(), std::string(16, 'w'), "students", "alumni/ob"}; }

/** token の発行に答え、それ以外は決めた応答を順に返す。 */
struct Github {
	Json replies = Json::array();
	Json sent = Json::array();
	int tokens = 0;
	std::string expires = core::to_iso8601(core::now_ms() + 3'600'000), authorization{}, app_authorization{};
	int token_status = 201;
	app::Outbound outbound() {
		return [this](const app::OutboundRequest& r) {
			const std::string api = "https://api.github.com";
			LAPILLI_CHECK(r.url.starts_with(api) && r.headers.at(0).first == "Authorization");
			if (r.url == api + "/app/installations/456/access_tokens") {
				++tokens;
				app_authorization = r.headers.at(0).second;
				return app::OutboundResponse{token_status, {}, dump(Json{{"token", "inst-" + std::to_string(tokens)}, {"expires_at", expires}})};
			}
			authorization = r.headers.at(0).second;
			const auto& reply = replies.at(sent.size());
			sent.push_back(Json{{"method", r.method}, {"path", r.url.substr(api.size())}, {"body", r.body.empty() ? Json(nullptr) : lapilli::json::parse(r.body)}});
			return app::OutboundResponse{reply.at(0).get<int>(), {}, reply.at(1).is_null() ? "" : dump(reply.at(1))};
		};
	}
};

/** 記録した操作を C++ の側で動かす。 */
Json run(app::glab::GithubOrg& org, const std::string& name) {
	if (name.starts_with("login")) return nullable(org.login_for(7));
	if (name == "追加") org.add_to_team("students", "a b");
	if (name == "追加の失敗") org.add_to_team("students", "a");
	if (name == "除外") org.remove_from_team("alumni/ob", "a");
	if (name == "居ない人の除外" || name == "除外の失敗") org.remove_from_team("students", "a");
	if (name.starts_with("一員") || name == "ちょうど 100 人" || name == "招待が見えない") return Json(org.team_members("students"));
	if (name == "権限") org.grant_team_repo("students", "glab-org/new app", "push");
	if (name == "権限の失敗") org.grant_team_repo("students", "glab-org/app", "pull");
	if (name == "名前の形") org.grant_team_repo("students", "app", "push");
	if (name.starts_with("組織の設定")) org.apply_org_settings();
	return nullptr;
}

} // namespace

LAPILLI_TEST("GLab の設定は Node 版と同じ環境変数から同じに読む") {
	for (const auto& sample : data().at("configs")) {
		const auto got = app::read_glab_config([&sample](const std::string& name) -> std::optional<std::string> {
			const auto it = sample.at("env").find(name);
			return it == sample.at("env").end() ? std::nullopt : std::optional(it->get<std::string>());
		});
		Json value;
		if (got) {
			value = Json{{"organizationId", got->organization_id}, {"github", nullptr}};
			if (const auto& g = got->github) {
				value["github"] = Json{{"org", g->org}, {"appId", g->app_id}, {"installationId", g->installation_id}, {"privateKeyPem", g->private_key_pem},
				                       {"webhookSecret", g->webhook_secret}, {"studentTeam", g->student_team}, {"alumniTeam", g->alumni_team}};
			}
		}
		LAPILLI_CHECK_EQ(dump(value), dump(sample.at("value")));
	}
}

LAPILLI_TEST("区分の遷移とチームの照合は Node 版と同じ") {
	for (const auto& sample : data().at("transitions")) {
		std::optional<app::glab::Membership> current;
		if (const auto& c = sample.at("current"); !c.is_null()) current = {c.at("status").get<std::string>(), c.at("joinedAt").get<std::string>(), maybe(c.at("alumniAt"))};
		Json got;
		try {
			const auto next = app::glab::transition(current, sample.at("action").get<std::string>(), data().at("now").get<std::string>());
			got = Json{{"ok", true}, {"next", Json{{"status", next.status}, {"joinedAt", next.joined_at}, {"alumniAt", nullable(next.alumni_at)}}}};
		} catch (const app::AppError& e) {
			LAPILLI_CHECK(e.status() == 409 && e.code() == "glab_transition_invalid");
			got = Json{{"ok", false}, {"reason", e.what()}};
		}
		LAPILLI_CHECK_EQ(dump(got), dump(sample.at("value")));
	}
	for (const auto& sample : data().at("reconciles")) {
		std::vector<app::glab::Recorded> records;
		for (const auto& r : sample.at("records")) {
			records.push_back({r.at("userId").get<std::string>(), r.at("displayName").get<std::string>(), r.at("status").get<std::string>(), maybe(r.at("githubLogin"))});
		}
		LAPILLI_CHECK_EQ(dump(app::glab::reconcile(records, sample.at("students").get<std::vector<std::string>>(), sample.at("alumni").get<std::vector<std::string>>())),
		                 dump(sample.at("value")));
	}
}

LAPILLI_TEST("GitHub 組織への要求と失敗の文言は Node 版と同じ") {
	for (const auto& sample : data().at("operations")) {
		const auto name = sample.at("name").get<std::string>();
		Github github{sample.at("replies")};
		app::glab::GithubOrg org(github_config(), github.outbound());
		std::string got;
		try {
			got = dump(run(org, name));
		} catch (const app::glab::GithubError& e) {
			got = e.what();
		}
		LAPILLI_CHECK_EQ(name + " " + got, name + " " + (sample.contains("error") ? sample.at("error").get<std::string>() : dump(sample.at("value"))));
		LAPILLI_CHECK_EQ(dump(github.sent), dump(sample.at("sent")));
	}
}

LAPILLI_TEST("App の JWT で installation token を取り、期限の 1 分前まで使い回す") {
	const auto jwt = app::glab::app_jwt("123", key().private_pem(), 1000);
	const auto dot = jwt.rfind('.');
	LAPILLI_CHECK_EQ(jwt.substr(0, dot), data().at("jwt").get<std::string>());
	LAPILLI_CHECK(core::rsa::Key::public_from_pem(key().public_pem()).verify_sha256(jwt.substr(0, dot), *lapilli::crypto::base64url_decode(jwt.substr(dot + 1))));
	Github github;
	for (int i = 0; i < 4; ++i) github.replies.push_back(Json::array({200, Json{{"login", "x"}}}));
	app::glab::GithubOrg org(github_config(), github.outbound());
	org.login_for(1);
	org.login_for(2);
	LAPILLI_CHECK(github.tokens == 1 && github.authorization == "Bearer inst-1" && github.app_authorization.starts_with("Bearer eyJ"));
	github.expires = core::to_iso8601(core::now_ms() + 59'000);
	app::glab::GithubOrg soon(github_config(), github.outbound());
	soon.login_for(1);
	soon.login_for(2);
	LAPILLI_CHECK_EQ(github.tokens, 3);
	github.token_status = 401;
	const auto failure = [&](app::GlabConfig::Github config) -> std::string {
		try {
			app::glab::GithubOrg(std::move(config), github.outbound()).login_for(1);
		} catch (const app::glab::GithubError& e) {
			return e.what();
		}
		return "";
	};
	LAPILLI_CHECK_EQ(failure(github_config()), std::string("GitHub App installation token failed (401)"));
	auto broken = github_config();
	broken.private_key_pem = "-----BEGIN PRIVATE KEY-----\nAAAA\n-----END PRIVATE KEY-----";
	LAPILLI_CHECK_EQ(failure(broken), std::string("GitHub App private key is not usable"));
}

LAPILLI_TEST("webhook の署名は Node 版と同じものだけを通す") {
	for (const auto& sample : data().at("signatures")) {
		LAPILLI_CHECK_EQ(app::glab::verify_webhook_signature(data().at("secret").get<std::string>(), data().at("body").get<std::string>(), sample.at("header").get<std::string>()),
		                 sample.at("value").get<bool>());
	}
}

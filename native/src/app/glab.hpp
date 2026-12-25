// Domain: glab-membership
// @implements SPEC-GLAB-MEMBERSHIP-GITHUB
#pragma once
// GLab の在籍 (在校生 / OB) の記録と、GitHub 組織のチームへの反映 (server/src/glab/、spec/feature/glab-membership-github.md)。
//
// 区分を変えられるのは GLab 組織の leader 以上かシステム管理者で、自分の区分は変えられない。
// 記録が正本で、GitHub への反映の失敗は記録を戻さずに理由を残す (sync でやり直せる)。

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app/outbound.hpp"
#include "app/session_store.hpp"

namespace cr::app {
class Dispatcher;
}

namespace cr::app::glab {

/** GitHub の応答が期待と違った。文言は決まったものと status だけ。 */
class GithubError : public std::runtime_error {
public:
	using std::runtime_error::runtime_error;
};

/** GitHub 組織への操作。App の JWT → installation token の順に認証し、token は期限の 1 分前まで使い回す。thread-safe。 */
// Thread-safety: thread-safe。token の取り直しは 1 つずつ行う。
class GithubOrg {
public:
	GithubOrg(GlabConfig::Github config, Outbound fetch) : config_(std::move(config)), fetch_(std::move(fetch)) {}

	/** token を取っておく (使い回せれば呼ばない)。ほかの操作も、要れば自分で取る。 */
	void authenticate() { installation_token(); }
	/** 数値 ID の今の login。居なければ nullopt。 */
	std::optional<std::string> login_for(std::int64_t github_id);
	/** 組織に未参加なら GitHub が招待を送る。 */
	void add_to_team(const std::string& team, const std::string& login);
	void remove_from_team(const std::string& team, const std::string& login);
	/** チームの一員と、招待中の人。 */
	std::vector<std::string> team_members(const std::string& team);
	void grant_team_repo(const std::string& team, const std::string& full_name, const std::string& permission);
	/** メンバーは private のリポジトリだけを作れ、既定の権限は無い。 */
	void apply_org_settings();
	[[nodiscard]] const GlabConfig::Github& config() const { return config_; }

private:
	OutboundResponse request(const std::string& method, const std::string& path, const Json* body = nullptr);
	std::string installation_token();
	[[nodiscard]] std::string team_path(const std::string& team) const;

	const GlabConfig::Github config_;
	const Outbound fetch_;
	std::mutex mutex_;
	std::string token_;
	std::int64_t token_expires_ = 0;
};

/** GitHub App の JWT (RS256、60 秒前から 9 分後まで)。 */
std::string app_jwt(const std::string& app_id, const std::string& private_key_pem, std::int64_t now_seconds);

/** GitHub の設定が揃っていれば組織への口を持つ。プロセスに 1 つ。 */
struct Runtime {
	Runtime(const Config& config, Outbound fetch) {
		if (config.glab && config.glab->github) github = std::make_unique<GithubOrg>(*config.glab->github, std::move(fetch));
	}
	std::unique_ptr<GithubOrg> github;
};

struct Membership {
	std::string status; // student / alumni
	std::string joined_at;
	std::optional<std::string> alumni_at;
	bool operator==(const Membership&) const = default;
};
/** 入会は未記録の人だけ、OB 化は在校生だけ、在校生に戻すのは OB だけ。だめなら 409。 */
Membership transition(const std::optional<Membership>& current, const std::string& action, const std::string& now);

struct Recorded {
	std::string user_id, display_name, status;
	std::optional<std::string> github_login; // 未連携なら無い
};
/** チームと記録の食い違い。login は大文字小文字を区別しない。 */
Json reconcile(const std::vector<Recorded>& records, const std::vector<std::string>& student_team, const std::vector<std::string>& alumni_team);

bool verify_webhook_signature(const std::string& secret, const std::string& body, const std::string& header);
/** POST /api/glab/github/webhook。在校生が作ったリポジトリにだけ、在校生チーム=push・OB チーム=pull を付ける。失敗は例外。 */
Json webhook(io::Database& db, const Config& config, Runtime* runtime, const std::string& signature, const std::string& event, const std::string& body);

/** /auth の module "glab_membership"。 */
void register_commands(Dispatcher& dispatcher, Runtime& runtime);

} // namespace cr::app::glab

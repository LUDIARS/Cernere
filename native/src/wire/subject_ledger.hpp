// Domain: service-link
// @spec サービス間の接続の API / 利用者の証明
#pragma once
// 利用者の証明を出したログインと、それを見張っているサービスの控え。失効には、サービスごとに 1 から続く番号を付け、
// 受け取りが分かるまで残す。ログインの状態を読むこと、時計を見ること、応答を送ることは、使う側が行う。

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "app/service.hpp"

namespace cr::wire {

struct SubjectLogin {
	app::service::SessionLogin login;
	std::string id;                  // 証明の login。相手ごとに違う
	std::string caller, audience;    // サービスの名前
	std::string audience_key;        // audience の登録の key
	std::set<std::string> actions{}; // これまでに委ねた操作の全部
	std::string consent{};           // audience への同意の版
	std::string mark{};              // 最後に確かめたときの、利用者と登録の版。空なら、まだ確かめていない
	bool revoked = false;            // 一度 true になったら戻らない
};
using SubjectLoginPtr = std::shared_ptr<SubjectLogin>;

/** 証明の login。同じログインと相手からは、いつも同じ値になる。 */
std::string subject_login_id(const app::service::SessionLogin& login, std::string_view audience);

struct Revocations {
	std::int64_t seq = 0;
	std::vector<std::string> logins;
};

// Thread-safety: not thread-safe。使う側が 1 つの mutex で守る。SubjectLogin の変わる項目も、同じ mutex の中で読み書きする。
class SubjectLedger {
public:
	explicit SubjectLedger(std::size_t watches_per_service) : limit_(watches_per_service) {}

	// ── 呼ぶ側 ──

	/** 控えにあるログイン。無ければ、今のものを加える。 */
	SubjectLoginPtr keep(SubjectLogin login);
	[[nodiscard]] SubjectLoginPtr find(std::string_view caller, std::string_view id) const;
	/** 呼ぶ側でのログアウト。binding のログインを、全部の相手で失効させる。 */
	void end_login(std::string_view caller, std::string_view binding);
	/** 証明の期限も過ぎて、だれも見張っていないログインを捨てる。proof_ms は証明の最長の期限。 */
	void prune(std::int64_t now_ms, std::int64_t proof_ms);

	// ── 受ける側 ──

	/** 見張りに入れて番号を返す。もう入っていれば、番号だけを新しくする。上限なら空。 */
	std::optional<std::int64_t> watch(const std::string& service, const SubjectLoginPtr& login);
	/** 番号で見張りをやめる。番号が替わった見張りは残る。 */
	void release(std::string_view service, const std::set<std::int64_t>& numbers);
	/** after までの受け取りを済ませ、その後の失効を返す。after が、まだ付けていない番号なら空。 */
	std::optional<Revocations> read(const std::string& service, std::int64_t after);
	[[nodiscard]] bool watching(std::string_view service) const;

	/** サービスのセッションが終わった。出した証明を全部失効させ、見張りと番号を捨てる。 */
	void end_service(std::string_view service);
	/** 失効したログインを、見張りから知らせへ移す。 */
	void settle();
	/** 見張られていて、失効していないログイン。重なりは無い。 */
	[[nodiscard]] std::vector<SubjectLoginPtr> watched() const;

private:
	struct Watch {
		SubjectLoginPtr login;
		std::int64_t number = 0;
	};
	struct Watcher {
		std::map<std::string, Watch, std::less<>> watches; // login の id → 見張り
		std::int64_t last_number = 0;
		std::int64_t acknowledged = 0;    // ここまでの失効は、受け取りが分かった
		std::deque<std::string> revoked;  // acknowledged の次から続く
	};

	std::size_t limit_;
	std::map<std::string, std::map<std::string, SubjectLoginPtr, std::less<>>, std::less<>> logins_; // 呼ぶ側 → id → ログイン
	std::map<std::string, Watcher, std::less<>> watchers_;
};

} // namespace cr::wire

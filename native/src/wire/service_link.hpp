// Domain: service-link
// @spec サービス間の接続の API
#pragma once
// サービス間の接続の受け口。登録した鍵を示した相手だけとつながり、相手の一覧と、ほかのサービスを呼ぶための資格を渡し、サービスの資格で呼ぶ操作を受ける。
//
// - セッションは 1 つのサービスに 1 つ。開くときだけ client id と secret を確かめ、その後は短い token で確かめる。
// - 登録・鍵・組の変化は DB を見て知る (Node 版や運用のコマンドが変えた分も同じ)。変わったら、待っている要求にすぐ答え、張ってある接続を見直す。
// - DB を読めない間は、古い一覧で答えない。
// - 利用者の証明を出し、受けたサービスが見張っているログインの失効を知らせる。控えはこのプロセスの中だけに持ち、セッションが終われば捨てる。

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "app/auth_http.hpp"
#include "app/project_dispatch.hpp"

namespace cr::wire {
namespace delegation { class Authority; }

struct LinkLimits {
	std::chrono::milliseconds look{1000};     // DB を見る間隔
	std::chrono::milliseconds hold{10000};    // 変化を待つ要求に、変化が無いと答えるまで
	std::chrono::milliseconds silence{15000}; // 相手が次を頼まないまま、これを過ぎたらセッションを終える
	std::chrono::milliseconds stale{5000};    // DB をこれより長く読めていなければ、答えを断る
	std::size_t watches = 4096;               // 1 つのサービスが見張れるログインの数
};

// Thread-safety: thread-safe。作るときに待ち受けを始め、壊すときに止める。
class ServiceLink {
public:
	/** config の service_link と paseto、deps の projects と external が要る。待ち受けられなければ std::runtime_error。 */
	ServiceLink(const app::AuthDeps& deps, const app::ProjectDispatcher& dispatcher, LinkLimits limits = {}, std::string local_name = {},
	            delegation::Authority* authority = nullptr);
	~ServiceLink();
	ServiceLink(const ServiceLink&) = delete;
	ServiceLink& operator=(const ServiceLink&) = delete;

	/** 別の PC からの待ち受けの port。開いていなければ 0。 */
	[[nodiscard]] std::uint16_t remote_port() const;
	/** 自分の公開鍵の指紋。各サービスの設定に渡す値。 */
	[[nodiscard]] const std::string& key_sha256() const;

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

/**
 * config の service_link で受け口を開けるかを、別の名前と空いている port で確かめ、すぐに閉じる。だれもつながせない。
 * 動いている Cernere の隣で使える。返すのは開いた場所 (表示用)。決めた port が空いているかは見ない。開けなければ例外 (文に秘密は入らない)。
 */
std::string try_service_link(const app::Config& config);

} // namespace cr::wire

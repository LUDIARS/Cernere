// Domain: web-frontend
// @spec 画面の配信
#pragma once
// 画面を、サーバ自身が配る。HTML は Portus の markup で組み立てる。CSS・JS・アイコン (native/web) は実行ファイルに埋め込むので、
// 画面とサーバの版はずれない。
//
//   GET  /login など        外側だけの HTML。人のデータは入らない
//   POST /screen/<アドレス>  その画面の中身の HTML。ログインが要る画面は、API と同じ bearer token で確かめる
//   GET  /assets/<版>/…     埋め込んだファイル。埋め込んだ一覧と、名前が全部合ったものだけを返す
//
// 画面用の待受 (CERNERE_SCREEN_PORT) に来た要求だけをここで見る。API と WebSocket は、ふつうの待受と同じ経路へ渡す。

#include <chrono>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "app/http_reply.hpp"
#include "app/screen_desk.hpp"

namespace cr::app::screens {

/** 埋め込んだファイル。path は native/web からの相対 ("js/screen.js")。 */
struct File {
	std::string_view path;
	std::string_view content;
};
/** cmake/EmbedScreens.cmake が作る。 */
std::span<const File> embedded_files();

enum class Route {
	/** 形の崩れた要求 (400)。 */
	malformed,
	/** この機械の中だけで使う経路 (404)。 */
	hidden,
	/** API・WebSocket・OAuth。 */
	service,
	/** 画面の中身 (Site::part)。 */
	part,
	/** 外側の HTML と、埋め込んだファイル (Site::answer)。 */
	screen,
};
Route route_of(const front::Request& request);

/** 埋め込みを許す相手だけを並べた frame-ancestors。相手の書き方がおかしければ std::invalid_argument。 */
std::string frame_ancestors(std::span<const std::string> origins);

/** 起動のあとは変わらない。thread-safe。 */
class Site {
public:
	/** ほかのサービスの画面の中に出してよい相手の一覧を読む。失敗は例外。 */
	using OriginSource = std::function<std::vector<std::string>()>;

	Site(std::span<const File> files, OriginSource origins);

	/** 答えるのに DB を待つことがある要求か (そうなら answer を worker で呼ぶ)。 */
	[[nodiscard]] bool may_wait(const front::Request& request) const;
	/** route_of が screen の要求に答える。 */
	[[nodiscard]] front::Response answer(const front::Request& request);
	/** route_of が part の要求に答える。DB を待つので worker で呼ぶ。 */
	[[nodiscard]] static front::Response part(Desk::Services services, const front::Request& request, AuthRequestCtx context);

private:
	struct Asset {
		std::string_view content;
		std::string_view type;
	};
	/** 版の部分を除いた名前で引く。無ければ nullptr。 */
	[[nodiscard]] const Asset* asset(std::string_view path) const;
	[[nodiscard]] front::Response document(const front::Request& request);
	std::string embedding_policy();

	std::unordered_map<std::string_view, Asset> assets_;
	std::string version_;
	OriginSource origins_;

	std::mutex policy_mu_;
	std::string policy_;
	std::chrono::steady_clock::time_point policy_until_{};
};

} // namespace cr::app::screens

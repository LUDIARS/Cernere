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
// どの要求をここへ渡すかと、どの応答にも付けるヘッダは app/browser.cpp。

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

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

/** POST /screen/… か (Site::part へ渡す)。 */
bool is_part(std::string_view path);

/** 作ったあとは変わらない。thread-safe。 */
class Site {
public:
	/** ほかのサービスの画面の中に出してよい相手までを書いた CSP。読めなければ例外。 */
	using Policy = std::function<std::string()>;

	explicit Site(std::span<const File> files);

	/** 外側の HTML か、埋め込んだファイル。method は GET か HEAD。DB を待つことがあるので worker で呼ぶ。 */
	[[nodiscard]] front::Response answer(const front::Request& request, const Policy& policy) const;
	/** 画面の中身。DB を待つので worker で呼ぶ。 */
	[[nodiscard]] static front::Response part(Desk::Services services, const front::Request& request, AuthRequestCtx context);

private:
	struct Asset {
		std::string_view content;
		std::string_view type;
	};
	/** 版の部分を除いた名前で引く。無ければ nullptr。 */
	[[nodiscard]] const Asset* asset(std::string_view path) const;

	std::unordered_map<std::string_view, Asset> assets_;
	std::string version_;
};

} // namespace cr::app::screens

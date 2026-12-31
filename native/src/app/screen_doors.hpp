// Domain: web-frontend
// @spec 画面の配信 / 2. 外側の HTML
#pragma once
// ログインの前に開く画面。中身は決まった HTML で、動きは js/<script>.js が付ける。
// 動きが付く前に押すと、名前などがアドレスに出てしまうので、それまで inert にしておく (js/page.js が外す)。

#include <string_view>

#include "app/http_reply.hpp"
#include "portus/markup.hpp"

namespace cr::app::screens {

struct Door {
	std::string_view path;
	std::string_view title;
	std::string_view script;
	portus::markup::Html (*body)(const front::Request&) = nullptr;
};
/** path の画面。無ければ nullptr。 */
const Door* door_at(std::string_view path);

} // namespace cr::app::screens

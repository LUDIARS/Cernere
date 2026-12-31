// Domain: web-frontend
#pragma once
// ブラウザへ開く口。画面 (app/screens.hpp) を配り、公開してよい API と WebSocket だけを、同じサーバの経路へ渡す。
// 中継はしない (接続・認証・上限は、もう一方の口と同じ物を使う)。
// Thread-safety: Browser は作ったあと変えない。policy だけ mutex で守る。

#include <chrono>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>

#include "app/http_routes.hpp"
#include "app/screens.hpp"
#include "core/env.hpp"

namespace cr::app::front {

struct Browser {
	unsigned short port{};
	screens::Site screens;
	/** Concordia の本人認可の結果を受け取る、同じ機械のアドレス。使わなければ空。 */
	std::string owner_receiver;
	mutable std::mutex mutex;
	mutable std::string policy;
	mutable std::chrono::steady_clock::time_point expires{};
};

/** CERNERE_WEB_PORT が無ければ null (口を開かない)。設定に誤りがあれば core::ConfigError。 */
std::shared_ptr<const Browser> load_browser(const core::EnvSource&, const Config&, std::span<const screens::File> files);
/** 受けてよい要求行か。どこで読んでも同じ意味になるパスだけを受ける。 */
bool browser_target(std::string_view target);
/** 公開してよい API か。 */
bool public_api(std::string_view path);
/** 画面を埋め込んでよい相手から CSP を作る。相手が 0 件なら自分だけ。一覧の形が違えば例外 (呼ぶ側は画面を出さない)。 */
std::string embedding_policy(const Json& origins);
/** ブラウザ向けの口に来た要求 1 つに答える。 */
void browser_request(const std::shared_ptr<const Browser>&, const std::shared_ptr<WsServer::Impl>&, Request&&, lapilli::http::Responder);

} // namespace cr::app::front

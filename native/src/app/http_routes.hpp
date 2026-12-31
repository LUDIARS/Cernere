// Domain: websocket-transport
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 3. 外から届く受け口の一覧 (移植の単位) / 3.1 HTTP
#pragma once
// HTTP の 1 要求。決まった経路へ渡し、WebSocket の upgrade は認証してから接続を開く。app/ の外からは使わない。
// 受け口 (読み書き・上限・keep-alive) は Lapilli の Server が持つ。ここは I/O スレッドで呼ばれるので、
// DB / Redis を待つ処理は worker に渡し、結果が出てから応答する。

#include <memory>

#include "app/http_reply.hpp"
#include "app/ws_server_impl.hpp"
#include "lapilli/http/server.hpp"

namespace cr::app::front {

/** 1 つの要求を経路へ渡す (http_routes.cpp)。upgrade の要求は handle_upgrade へ。 */
void handle_request(const std::shared_ptr<WsServer::Impl>& server, Request&& request, lapilli::http::Responder responder);

/** 画面用の待受に来た要求。画面に答え、API と WebSocket は handle_request へ渡す。 */
void handle_screen_request(const std::shared_ptr<WsServer::Impl>& server, Request&& request, lapilli::http::Responder responder);

/** WebSocket の upgrade (http_upgrade.cpp)。/auth・/ws/project だけ。資格情報を worker で確かめてから開く。 */
void handle_upgrade(const std::shared_ptr<WsServer::Impl>& server, Request&& request, lapilli::http::Responder responder);

} // namespace cr::app::front

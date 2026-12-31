// Domain: websocket-transport
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 3. 外から届く受け口の一覧 (移植の単位)
#pragma once
// HTTP と /auth・/ws/project WebSocket の受け口 (uWebSockets.js の app.ts / ws/handler.ts の置き換え)。
// 読み書き・上限・keep-alive は Lapilli の Server (lapilli/http/server.hpp) が持ち、ここは経路と接続の中身を受け持つ。
//
// スレッドの分け方: ネットワーク I/O は Lapilli の I/O スレッド、Redis / Postgres を使う処理と接続ごとのタイマーは worker で行う。1 接続の受信・イベント配送・ping は接続ごとの待ち行列で 1 つずつ順に処理する
// (session-registry.ts の「ソケットごとに直列化し、届ける直前に再検証」と同じ順序の保証)。

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "app/config.hpp"
#include "app/mfa.hpp"
#include "app/dispatch.hpp"
#include "app/external.hpp"
#include "app/glab.hpp"
#include "app/oidc_keys.hpp"
#include "app/project_dispatch.hpp"
#include "app/project_registry.hpp"
#include "app/session_registry.hpp"
#include "app/session_store.hpp"
#include "core/guest_slots.hpp"

namespace cr::app::chain {
class Service;
}

namespace cr::app {

struct ServerLimits {
	std::size_t http_header_bytes = 16 * 1024;
	std::size_t http_body_bytes = 256 * 1024;
	/** /auth の 1 メッセージ (app.ts の maxPayloadLength)。 */
	std::size_t ws_max_message_bytes = 1024 * 1024;
	std::chrono::seconds ws_idle_timeout{120};
	std::chrono::milliseconds ping_interval{30'000};
	/** /ws/project の 1 メッセージ (app.ts の maxPayloadLength: 16 MiB) と ping の間隔。 */
	std::size_t project_ws_max_message_bytes = 16 * 1024 * 1024;
	std::chrono::milliseconds project_ping_interval{30'000};
	/** 1 接続で処理待ちにできるメッセージ・イベントの数。超えたら 1008 で切る。 */
	std::size_t ws_max_pending = 64;
	/** 1 接続で書き込み待ちにできる合計バイト数。超えたら (相手が読んでいない) 接続を切る。 */
	std::size_t ws_max_queued_bytes = 32 * 1024 * 1024;
	std::size_t max_connections = 10'000;
	core::GuestLimits guest;
	unsigned io_threads = 2;
	unsigned worker_threads = 8;
};

struct ServerDeps {
	const Config& config;
	io::Database& db;
	io::Redis& redis;
	SessionStore& sessions;
	Dispatcher& dispatcher;
	SessionRegistry& registry;
	ProjectRegistry& projects;
	ProjectDispatcher& project_dispatcher;
	/** OIDC の署名鍵。未設定なら OIDC / MCP の経路はすべて 503 oidc_disabled。 */
	const OidcKeys* oidc_keys = nullptr;
	/** 外部の本人確認 (OAuth 連携・企業認証の Cloudflare Access)。未設定ならどちらも使えない。 */
	External* external = nullptr;
	/** GLab の GitHub 組織への口。未設定なら webhook は 503。 */
	glab::Runtime* glab = nullptr;
	/** 画面から始めるチェーン。無ければ、その経路は 404。 */
	chain::Service* chains = nullptr;
};

namespace front {
struct Browser;
}

class WsServer {
public:
	WsServer(ServerDeps deps, ServerLimits limits = {});
	~WsServer();
	WsServer(const WsServer&) = delete;
	WsServer& operator=(const WsServer&) = delete;

	/** host:port で待ち受ける (port 0 は空きポート。何度でも呼べる)。実際のポートを返す。失敗は std::runtime_error。start の前に呼ぶ。 */
	unsigned short listen(const std::string& host, unsigned short port);
	/**
	 * ブラウザへ開く口 (画面、公開してよい API と WebSocket)。上限・worker・止め方は、もう一方の口と同じ物を使う。
	 * 実際のポートを返す。失敗は std::runtime_error。start の前に呼ぶ。
	 */
	unsigned short listen_browser(const std::string& host, unsigned short port, std::shared_ptr<const front::Browser> site);
	/** I/O スレッドと worker を動かす (戻る)。 */
	void start();
	/** 止めて、スレッドを待つ。 */
	void stop();
	/** SIGINT / SIGTERM まで待ってから止める。 */
	void run_until_signal();

	struct Impl;

private:
	std::shared_ptr<Impl> impl_;
};

} // namespace cr::app

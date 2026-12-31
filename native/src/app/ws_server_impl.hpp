// Domain: websocket-transport
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 3. 外から届く受け口の一覧 (移植の単位)
#pragma once
// WsServer の中で共有する状態 (HTTP の経路と WebSocket の接続が同じものを見る)。app/ の外からは使わない。
// Thread-safety: thread-safe (channels / stopping は atomic、live の一覧は live_mu で守る。
// deps / limits は作ったあと変えない。server と browser は、動かし始めてから止めるまで変えない。workers は Boost.Asio の io_context)。

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>

#include "app/ws_server.hpp"
#include "lapilli/http/server.hpp"

namespace cr::app {

/** WsServer の実体。経路・接続・worker が shared_ptr で握り、最後の接続が終わるまで残る。 */
struct WsServer::Impl : std::enable_shared_from_this<WsServer::Impl> {
	/** 依存と上限を受け取る (受け口は WsServer が作り、スレッドは WsServer::start が動かす)。 */
	Impl(ServerDeps server_deps, ServerLimits server_limits)
	    : deps(server_deps), limits(server_limits), guests(server_limits.guest) {}

	ServerDeps deps;
	ServerLimits limits;
	// HTTP と WebSocket の受け口 (Lapilli)。I/O スレッドはこの中にある。
	std::unique_ptr<lapilli::http::Server> server;
	/** ブラウザ向けの受け口。listen_browser を呼んだときだけある。 */
	std::unique_ptr<lapilli::http::Server> browser;
	// 仕事 (DB / Redis を待つ処理) と接続ごとのタイマー用。thread_pool ではなく自前のスレッドにして、
	// 終わるときに OpenSSL のスレッドごとの状態を解放する (OPENSSL_thread_stop)。
	boost::asio::io_context workers;
	std::optional<boost::asio::executor_work_guard<boost::asio::io_context::executor_type>> workers_guard;
	std::vector<std::thread> worker_threads;
	bool started = false;
	core::GuestSlots guests;
	/** 後始末まで終わっていない WebSocket の接続の数 (止めるときに 0 になるのを待つ)。 */
	std::atomic<std::size_t> channels{0};
	std::atomic<bool> stopping{false};

	// 止めるときに切る WebSocket の接続の一覧。値はその接続を切る関数。
	std::mutex live_mu;
	std::uint64_t next_live_id = 0;
	std::unordered_map<std::uint64_t, std::function<void()>> live;

	/** 止めるときに切る接続を登録し、解除に使う番号を返す。 */
	std::uint64_t track(std::function<void()> abort) {
		std::lock_guard lock(live_mu);
		const auto id = ++next_live_id;
		live.emplace(id, std::move(abort));
		return id;
	}
	/** 終わった接続を一覧から外す。 */
	void untrack(std::uint64_t id) {
		std::lock_guard lock(live_mu);
		live.erase(id);
	}
	/** 登録されている接続をすべて切る (止めるとき)。 */
	void abort_all() {
		std::vector<std::function<void()>> aborts;
		{
			std::lock_guard lock(live_mu);
			for (auto& [id, fn] : live) aborts.push_back(fn);
		}
		for (auto& fn : aborts) fn();
	}

	/** DB / Redis を待つ処理を動かす io_context。 */
	boost::asio::io_context& pool() { return workers; }
};

namespace front {

// WebSocket の接続 1 本の数え上げ (作ってから後始末が終わるまで)。
struct ConnectionSlot {
	std::shared_ptr<WsServer::Impl> server;
	/** 1 本を数える (壊れるときに 1 減らす)。 */
	explicit ConnectionSlot(std::shared_ptr<WsServer::Impl> owner) : server(std::move(owner)) { server->channels.fetch_add(1); }
	ConnectionSlot(const ConnectionSlot&) = delete;
	ConnectionSlot& operator=(const ConnectionSlot&) = delete;
	~ConnectionSlot() { server->channels.fetch_sub(1); }
};

} // namespace front

} // namespace cr::app

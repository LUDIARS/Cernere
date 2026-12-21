#pragma once
// WsServer の中で共有する状態 (受け口・HTTP の接続・WebSocket の接続が同じものを見る)。app/ の外からは使わない。
// Thread-safety: thread-safe (connections / stopping は atomic、live の一覧は live_mu で守る。
// deps / limits は作ったあと変えない。ioc / workers は Boost.Asio の io_context)。

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>

#include "app/ws_server.hpp"

namespace cr::app {

/** WsServer の実体。受け口・接続・worker が shared_ptr で握り、最後の接続が終わるまで残る。 */
struct WsServer::Impl : std::enable_shared_from_this<WsServer::Impl> {
	/** 依存と上限を受け取る (スレッドは WsServer::start が動かす)。 */
	Impl(ServerDeps server_deps, ServerLimits server_limits)
	    : deps(server_deps), limits(server_limits), guests(server_limits.guest) {}

	ServerDeps deps;
	ServerLimits limits;
	boost::asio::io_context ioc;
	std::optional<boost::asio::executor_work_guard<boost::asio::io_context::executor_type>> guard;
	// 仕事 (DB / Redis を待つ処理) 用。thread_pool ではなく自前のスレッドにして、
	// 終わるときに OpenSSL のスレッドごとの状態を解放する (OPENSSL_thread_stop)。
	boost::asio::io_context workers;
	std::optional<boost::asio::executor_work_guard<boost::asio::io_context::executor_type>> workers_guard;
	std::vector<std::thread> worker_threads;
	std::vector<std::thread> threads;
	std::vector<std::shared_ptr<boost::asio::ip::tcp::acceptor>> acceptors;
	core::GuestSlots guests;
	std::atomic<std::size_t> connections{0};
	std::atomic<bool> stopping{false};

	// 止めるときに切る接続の一覧 (HTTP / WS)。値はその接続のソケットを自分の executor で閉じる関数。
	// 閉じないまま io_context を止めると、待ち中の handler → 接続 → Impl → io_context の循環で残る。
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

	/** 次の接続を待ち、上限の内側なら HTTP の接続として始める。 */
	void do_accept(const std::shared_ptr<boost::asio::ip::tcp::acceptor>& acceptor);
	/** DB / Redis を待つ処理を動かす io_context。 */
	boost::asio::io_context& pool() { return workers; }
};

namespace front {

// 接続数の数え上げ (HTTP / WS どちらでも 1 本)。
struct ConnectionSlot {
	std::shared_ptr<WsServer::Impl> server;
	/** 数え上げ済みの 1 本を引き受ける (壊れるときに 1 減らす)。 */
	explicit ConnectionSlot(std::shared_ptr<WsServer::Impl> owner) : server(std::move(owner)) {}
	ConnectionSlot(const ConnectionSlot&) = delete;
	ConnectionSlot& operator=(const ConnectionSlot&) = delete;
	~ConnectionSlot() { server->connections.fetch_sub(1); }
};

/** 標準出力へ 1 行書く。複数スレッドの行が混ざらないよう 1 回の書き込みで出す。 */
inline void log_line(const std::string& line) {
	std::cout << (line + "\n") << std::flush;
}

} // namespace front

} // namespace cr::app

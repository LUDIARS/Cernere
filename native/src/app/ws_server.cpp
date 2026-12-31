// Domain: websocket-transport
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 3. 外から届く受け口の一覧 (移植の単位)
#include "app/ws_server.hpp"

#include <chrono>
#include <csignal>
#include <cstddef>
#include <limits>
#include <memory>
#include <thread>
#include <utility>

#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/system/error_code.hpp>
#include <openssl/crypto.h>

#include "app/browser.hpp"
#include "app/ws_server_impl.hpp"

namespace cr::app {

namespace asio = boost::asio;

WsServer::WsServer(ServerDeps deps, ServerLimits limits, std::shared_ptr<const front::Browser> browser) : impl_(std::make_shared<Impl>(deps, limits)) {
	lapilli::http::ServerOptions options;
	options.threads = limits.io_threads;
	options.ipv6_only = true; // "0.0.0.0" と "::" を同じポートで別々に待ち受ける
	options.limits.header_bytes = limits.http_header_bytes;
	options.limits.body_bytes = limits.http_body_bytes;
	options.limits.max_connections = limits.max_connections;
	options.limits.read_timeout = std::chrono::seconds(30);
	options.limits.write_timeout = std::chrono::seconds(30);
	options.limits.requests_per_connection = std::numeric_limits<std::size_t>::max();
	// 受け口は Impl が持つので、経路からは weak で引く (Impl → 受け口 → 経路 → Impl の循環にしない)。
	impl_->server = std::make_unique<lapilli::http::Server>(
	    std::move(options), [weak = std::weak_ptr<Impl>(impl_), browser = std::move(browser)](lapilli::http::ServerRequest&& request, lapilli::http::Responder responder) {
		    if (const auto impl = weak.lock()) {
                if (browser) front::browser_request(browser, impl, std::move(request), std::move(responder));
                else front::handle_request(impl, std::move(request), std::move(responder));
            }
	    });
}

WsServer::~WsServer() { stop(); }

unsigned short WsServer::listen(const std::string& host, unsigned short port) {
	return impl_->server->listen(host == "localhost" ? "127.0.0.1" : host, port);
}

void WsServer::start() {
	impl_->workers_guard.emplace(impl_->workers.get_executor());
	for (unsigned i = 0; i < impl_->limits.worker_threads; ++i) {
		impl_->worker_threads.emplace_back([impl = impl_] {
			impl->workers.run();
			OPENSSL_thread_stop();
		});
	}
	impl_->server->start();
	impl_->started = true;
}

void WsServer::stop() {
	if (!impl_ || impl_->stopping.exchange(true)) return;
	// 生きている WebSocket を切り、後始末 (ustate の更新を含む) が済んで全部が解放されるまで待つ (最大 5 秒)。
	if (impl_->started) {
		impl_->abort_all();
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (impl_->channels.load() > 0 && std::chrono::steady_clock::now() < deadline) {
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
	}
	impl_->server->stop();
	impl_->server->wait();
	impl_->workers_guard.reset();
	impl_->workers.stop();
	for (auto& t : impl_->worker_threads) {
		if (t.joinable()) t.join();
	}
	// 受け口を壊す: 残っている接続を切り、待ち中の処理を (この thread で) 流し切る。
	impl_->server.reset();
	// worker に残っていた処理 (応答待ちの経路・閉じた接続の後始末・取り消したタイマー) は Impl を握っている。
	// 走らせ切らないと Impl → io_context → handler → Impl の循環で残るので、ここで流し切る。
	for (int round = 0; round < 100; ++round) {
		impl_->workers.restart();
		if (impl_->workers.poll() == 0) break;
	}
}

void WsServer::run_until_signal() {
	asio::io_context signals_ctx;
	asio::signal_set signals(signals_ctx, SIGINT, SIGTERM);
	signals.async_wait([](boost::system::error_code, int) {});
	signals_ctx.run();
	stop();
}

} // namespace cr::app

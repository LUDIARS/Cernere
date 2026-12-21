#include "app/ws_server.hpp"

#include <chrono>
#include <csignal>
#include <cstddef>
#include <memory>
#include <thread>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/v6_only.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/asio/strand.hpp>
#include <boost/beast/core/error.hpp>
#include <openssl/crypto.h>

#include "app/http_session.hpp"
#include "app/ws_server_impl.hpp"

namespace cr::app {

namespace asio = boost::asio;
namespace beast = boost::beast;
using tcp = asio::ip::tcp;

void WsServer::Impl::do_accept(const std::shared_ptr<tcp::acceptor>& acceptor) {
	acceptor->async_accept(asio::make_strand(ioc), [self = shared_from_this(), acceptor](beast::error_code ec, tcp::socket socket) {
		if (ec) {
			if (!self->stopping.load() && acceptor->is_open()) self->do_accept(acceptor);
			return;
		}
		if (self->connections.fetch_add(1) >= self->limits.max_connections) {
			self->connections.fetch_sub(1);
			beast::error_code ignored;
			socket.close(ignored);
		} else {
			auto slot = std::make_unique<front::ConnectionSlot>(self);
			std::make_shared<front::HttpSession>(self, std::move(slot), std::move(socket))->start();
		}
		self->do_accept(acceptor);
	});
}

WsServer::WsServer(ServerDeps deps, ServerLimits limits) : impl_(std::make_shared<Impl>(deps, limits)) {}

WsServer::~WsServer() { stop(); }

unsigned short WsServer::listen(const std::string& host, unsigned short port) {
	const auto address = asio::ip::make_address(host == "localhost" ? "127.0.0.1" : host);
	auto acceptor = std::make_shared<tcp::acceptor>(impl_->ioc);
	const tcp::endpoint endpoint(address, port);
	acceptor->open(endpoint.protocol());
	acceptor->set_option(asio::socket_base::reuse_address(true));
	if (address.is_v6()) acceptor->set_option(asio::ip::v6_only(true));
	acceptor->bind(endpoint);
	acceptor->listen(asio::socket_base::max_listen_connections);
	impl_->acceptors.push_back(acceptor);
	impl_->do_accept(acceptor);
	return acceptor->local_endpoint().port();
}

void WsServer::start() {
	impl_->guard.emplace(impl_->ioc.get_executor());
	impl_->workers_guard.emplace(impl_->workers.get_executor());
	for (unsigned i = 0; i < impl_->limits.worker_threads; ++i) {
		impl_->worker_threads.emplace_back([impl = impl_] {
			impl->workers.run();
			OPENSSL_thread_stop();
		});
	}
	for (unsigned i = 0; i < impl_->limits.io_threads; ++i) {
		impl_->threads.emplace_back([impl = impl_] {
			impl->ioc.run();
			OPENSSL_thread_stop();
		});
	}
}

void WsServer::stop() {
	if (!impl_ || impl_->stopping.exchange(true)) return;
	for (auto& a : impl_->acceptors) {
		beast::error_code ec;
		a->close(ec);
	}
	// 生きている接続を切り、後始末 (ustate の更新を含む) が済んで全部が解放されるまで待つ (最大 5 秒)。
	if (!impl_->threads.empty()) {
		impl_->abort_all();
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (impl_->connections.load() > 0 && std::chrono::steady_clock::now() < deadline) {
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
	}
	impl_->guard.reset();
	impl_->ioc.stop();
	for (auto& t : impl_->threads) {
		if (t.joinable()) t.join();
	}
	impl_->workers_guard.reset();
	impl_->workers.stop();
	for (auto& t : impl_->worker_threads) {
		if (t.joinable()) t.join();
	}
	// stop() の時点でまだ待ち行列に残っていた handler (閉じた acceptor の accept 完了など) は Impl を握っている。
	// 走らせ切らないと Impl → io_context → handler → Impl の循環で残るので、ここで (この thread で) 流し切る。
	// 接続は閉じてあるので、どの handler も誤りで終わるか後始末だけをする。
	for (int round = 0; round < 100; ++round) {
		impl_->ioc.restart();
		impl_->workers.restart();
		const std::size_t ran = impl_->ioc.poll() + impl_->workers.poll();
		if (ran == 0) break;
	}
}

void WsServer::run_until_signal() {
	asio::io_context signals_ctx;
	asio::signal_set signals(signals_ctx, SIGINT, SIGTERM);
	signals.async_wait([](beast::error_code, int) {});
	signals_ctx.run();
	stop();
}

} // namespace cr::app

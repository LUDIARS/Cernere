// Domain: workload-authority
// @implements SPEC-WORKLOAD-AUTHORITY
// workload 専用の TLS の受け口。載せるのは workload の経路と 404 だけ (一般の API と WebSocket は載せない)。
// 要求は少なく、1 件ごとに DB と bcrypt を待つので、I/O と処理を同じ数本のスレッドで行う。

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/v6_only.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/ssl.hpp>
#include <openssl/crypto.h>

#include "app/workload.hpp"
#include "core/log.hpp"

namespace cr::app::workload {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
using tcp = asio::ip::tcp;

namespace {

constexpr unsigned thread_count = 4;
constexpr int max_connections = 256;
constexpr auto io_timeout = std::chrono::seconds(30);
constexpr std::size_t body_limit = 16'384;
constexpr std::size_t header_limit = 8'192;

/** 終わったら 1 つ減らす。 */
struct Slot {
	explicit Slot(std::atomic<int>& count) : count(&count) {}
	Slot(Slot&& other) noexcept : count(std::exchange(other.count, nullptr)) {}
	Slot(const Slot&) = delete;
	Slot& operator=(const Slot&) = delete;
	Slot& operator=(Slot&&) = delete;
	~Slot() {
		if (count != nullptr) --*count;
	}
	std::atomic<int>* count;
};

} // namespace

struct WorkloadListener::Impl {
	Impl(io::Database& db, SessionStore& sessions, const Config& config) : db(db), sessions(sessions), config(config) {}

	io::Database& db;
	SessionStore& sessions;
	const Config& config;
	// io を壊すと残っている接続も壊れるので、接続が使うものは io より先に作る。
	std::atomic<int> connections = 0;
	asio::ssl::context tls{asio::ssl::context::tls_server};
	asio::io_context io{static_cast<int>(thread_count)};
	std::vector<tcp::acceptor> acceptors; // start() まで
	std::vector<std::thread> threads;

	/** 受付の繰り返し。例外で止まると誰も気づかないので、1 件の失敗は記録して次へ進む (RULE_CODE_CPP §C1.7)。 */
	asio::awaitable<void> accept(tcp::acceptor acceptor) {
		while (true) {
			bool pause = false;
			try {
				tcp::socket socket(asio::make_strand(io));
				const auto [error] = co_await acceptor.async_accept(socket, asio::as_tuple(asio::use_awaitable));
				if (error == asio::error::operation_aborted) co_return;
				if (error) {
					pause = true;
				} else {
					const bool has_room = ++connections <= max_connections;
					Slot slot(connections); // 上限を超えたら、ここで返して閉じる
					const auto executor = socket.get_executor();
					if (has_room) asio::co_spawn(executor, session(std::move(socket), std::move(slot)), asio::detached);
				}
			} catch (...) {
				core::log::error("[workload] accept failed");
				pause = true;
			}
			if (!pause) continue;
			// 使えるファイル記述子が尽きたときなどに、空回りしない。
			asio::steady_timer wait(acceptor.get_executor(), std::chrono::milliseconds(100));
			co_await wait.async_wait(asio::as_tuple(asio::use_awaitable));
		}
	}

	asio::awaitable<void> session(tcp::socket socket, [[maybe_unused]] Slot slot) {
		// 切り離して動かすので、例外は全部ここで受ける (RULE_CODE_CPP §C1.7)。
		try {
			boost::system::error_code unknown_peer;
			const auto peer = socket.remote_endpoint(unknown_peer);
			asio::ssl::stream<beast::tcp_stream> stream(beast::tcp_stream(std::move(socket)), tls);
			auto& transport = beast::get_lowest_layer(stream);
			transport.expires_after(io_timeout);
			co_await stream.async_handshake(asio::ssl::stream_base::server, asio::use_awaitable);
			beast::flat_buffer buffer(header_limit + body_limit);
			for (bool keep = true; keep;) {
				http::request_parser<http::string_body> parser;
				parser.header_limit(header_limit);
				parser.body_limit(body_limit);
				transport.expires_after(io_timeout);
				const auto [error, size] = co_await http::async_read(stream, buffer, parser, asio::as_tuple(asio::use_awaitable));
				front::Response reply;
				if (error == http::error::body_limit) {
					reply = front::json_response(config, 400, Json{{"error", "Request body too large"}});
					keep = false;
				} else if (error == http::error::header_limit || error == http::error::buffer_overflow) {
					reply = front::json_response(config, 431, Json{{"error", "header_too_large"}});
					keep = false;
				} else if (error) {
					break; // 相手が閉じた・壊れた要求・時間切れ
				} else {
					const auto& message = parser.get();
					front::Request request;
					request.method = std::string(message.method_string());
					request.target = std::string(message.target());
					const auto query = request.target.find('?');
					request.path = request.target.substr(0, query);
					if (query != std::string::npos) request.query = request.target.substr(query + 1);
					for (const auto& field : message) request.headers.emplace_back(std::string(field.name_string()), std::string(field.value()));
					request.body = message.body();
					if (!unknown_peer) request.remote_address = peer.address().to_string();
					keep = message.keep_alive();
					transport.expires_never(); // 処理の時間は待ち時間に数えない
					reply = handle(db, sessions, config, request);
				}
				http::response<http::string_body> out(static_cast<http::status>(reply.status), 11);
				for (const auto& [name, value] : reply.headers) out.set(name, value);
				out.keep_alive(keep);
				out.body() = std::move(reply.body);
				out.prepare_payload();
				transport.expires_after(io_timeout);
				co_await http::async_write(stream, out, asio::use_awaitable);
			}
			transport.expires_after(std::chrono::seconds(5));
			co_await stream.async_shutdown(asio::as_tuple(asio::use_awaitable));
		} catch (const boost::system::system_error&) {
			// 握手の失敗・途中で切れた接続。
		} catch (...) {
			core::log::error("[workload] connection failed");
		}
	}
};

WorkloadListener::WorkloadListener(io::Database& db, SessionStore& sessions, const Config& config) : impl_(std::make_unique<Impl>(db, sessions, config)) {
	if (!config.workload_tls) throw std::invalid_argument("The workload TLS listener is not configured");
	auto& tls = impl_->tls;
	tls.set_options(asio::ssl::context::default_workarounds | asio::ssl::context::no_tlsv1 | asio::ssl::context::no_tlsv1_1 | asio::ssl::context::no_compression);
	tls.use_certificate_chain_file(config.workload_tls->cert_file);
	tls.use_private_key_file(config.workload_tls->key_file, asio::ssl::context::pem);
}

WorkloadListener::~WorkloadListener() { stop(); }

unsigned short WorkloadListener::listen(const std::string& host, unsigned short port) {
	const tcp::endpoint endpoint(asio::ip::make_address(host == "localhost" ? "127.0.0.1" : host), port);
	tcp::acceptor acceptor(impl_->io);
	acceptor.open(endpoint.protocol());
	acceptor.set_option(tcp::acceptor::reuse_address(true));
	if (endpoint.address().is_v6()) acceptor.set_option(asio::ip::v6_only{true});
	acceptor.bind(endpoint);
	acceptor.listen();
	const auto bound = acceptor.local_endpoint().port();
	impl_->acceptors.push_back(std::move(acceptor));
	return bound;
}

void WorkloadListener::start() {
	for (auto& acceptor : impl_->acceptors) asio::co_spawn(impl_->io, impl_->accept(std::move(acceptor)), asio::detached);
	impl_->acceptors.clear(); // 受付の coroutine が持つ
	for (unsigned i = 0; i < thread_count; ++i) {
		impl_->threads.emplace_back([this] {
			impl_->io.run();
			OPENSSL_thread_stop();
		});
	}
}

void WorkloadListener::stop() {
	impl_->io.stop();
	for (auto& thread : impl_->threads) thread.join();
	impl_->threads.clear();
}

} // namespace cr::app::workload

#pragma once
// HTTP の 1 接続。要求を読み、決まった経路へ渡し、WebSocket の upgrade は認証してから接続を引き渡す。
// app/ の外からは使わない。
// Thread-safety: thread-compatible (start のあとは接続の strand の中だけで動く。
// DB / Redis を待つ処理は worker に渡し、結果を strand に戻してから応答する)。

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http/parser.hpp>
#include <boost/beast/http/string_body.hpp>

#include "app/http_reply.hpp"
#include "app/session_store.hpp"
#include "app/ws_server_impl.hpp"

namespace cr::app::front {

class HttpSession : public std::enable_shared_from_this<HttpSession> {
public:
	HttpSession(std::shared_ptr<WsServer::Impl> server, std::unique_ptr<ConnectionSlot> slot,
	            boost::asio::ip::tcp::socket&& socket);
	HttpSession(const HttpSession&) = delete;
	HttpSession& operator=(const HttpSession&) = delete;
	~HttpSession();

	void start();

private:
	// ── 読み書きと経路 (http_session.cpp) ──
	void do_read();
	void on_read(boost::beast::error_code ec, std::size_t bytes);
	Response handle_http(const Request& req);
	// POST /api/auth/:action (1 階層) と /api/auth/exchange/self・/api/auth/code/exchange。それ以外の /api/auth/... は別の受け口 (未移植は 404)。
	static std::optional<std::string> auth_action(const Request& req);
	// /api/auth/mfa/* (http/mfa-routes.ts): GET status と POST の決まった action だけ。
	static std::optional<std::string> mfa_action(const Request& req);
	void handle_mfa(Request req, std::string action);
	// action が空なら GET /api/auth/me。
	void handle_auth(Request req, std::string action);
	void write(Response res);
	void shutdown();

	// ── WebSocket の upgrade (http_upgrade.cpp) ──
	void handle_upgrade(Request req);
	// /ws/project: project トークン (bearer subprotocol か ?token=) を worker で検証し、合わなければ 401。
	void handle_project_upgrade(Request req);
	void finish_upgrade(Request req, const std::optional<SessionStore::WsAuth>& auth, bool failed,
	                    const std::optional<std::string>& ip, const std::optional<std::string>& echo);

	std::shared_ptr<WsServer::Impl> server_;
	std::unique_ptr<ConnectionSlot> slot_;
	boost::beast::tcp_stream stream_;
	boost::beast::flat_buffer buffer_;
	std::optional<boost::beast::http::request_parser<boost::beast::http::string_body>> parser_;
	std::uint64_t live_id_ = 0;
};

} // namespace cr::app::front

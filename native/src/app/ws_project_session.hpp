#pragma once
// /ws/project の 1 接続 (ws/project-handler.ts)。app/ の外からは使わない。
// Thread-safety: thread-compatible (registered_ は worker の待ち行列の中だけ、
// タイマーは接続の strand の中だけで触る。claims_ / connection_id_ / ip_ は作ったあと変えない)。

#include <memory>
#include <optional>
#include <string>

#include <boost/asio/steady_timer.hpp>

#include "app/project_dispatch.hpp"
#include "app/ws_channel.hpp"

namespace cr::app::front {

/** project トークンで開いた /ws/project の接続。要求ごとに期限と資格情報の世代を確かめる。 */
class ProjectWsSession final : public WsChannel {
public:
	/** 検証済みの claims と接続元を受け取る (接続を開くのは accept)。 */
	ProjectWsSession(std::shared_ptr<WsServer::Impl> server, std::unique_ptr<ConnectionSlot> slot,
	                 boost::beast::tcp_stream&& stream, ProjectClaims claims, std::optional<std::string> ip);

private:
	void cancel_timers() override;
	void on_open_task() override;
	void handle_text(const std::string& text) override;
	void on_close_task() override;

	void arm_ping();

	boost::asio::steady_timer ping_timer_;
	boost::asio::steady_timer expiry_timer_;
	ProjectClaims claims_;
	std::string connection_id_;
	std::optional<std::string> ip_;
	bool registered_ = false; // worker の待ち行列の中だけで触る
};

} // namespace cr::app::front

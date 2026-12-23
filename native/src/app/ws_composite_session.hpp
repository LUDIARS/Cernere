#pragma once
// /auth/composite-ws の 1 接続 (ws/composite-auth.ts)。app/ の外からは使わない。
// ticket は返事にもログにも出さない。1 メッセージごとに Redis の認証セッションと利用者の世代を確かめ直す。
// Thread-safety: thread-compatible (done_ は worker の待ち行列の中だけ、timer_ はタイマーの strand の中だけで触る。
// ticket_ は作ったあと変えない)。

#include <chrono>
#include <memory>
#include <optional>
#include <string>

#include <boost/asio/steady_timer.hpp>

#include "app/ws_channel.hpp"

namespace cr::app::front {

/** 合成ログインの端末確認の接続。確認が済むか断ると、理由を付けて閉じる。 */
class CompositeWsSession final : public WsChannel {
public:
	/** 有効なことを確かめた ticket を受け取る (接続を開くのは open)。 */
	CompositeWsSession(std::shared_ptr<WsServer::Impl> server, std::string ticket);

private:
	[[nodiscard]] std::chrono::seconds idle_timeout() const override;
	void cancel_timers() override;
	void on_open_task() override;
	void handle_text(const std::string& text) override;
	void on_close_task() override {}

	void arm_ping();
	/** 認証セッションを 1 歩進める。message が無ければ接続した直後。 */
	void run(const std::optional<std::string>& message);

	boost::asio::steady_timer timer_;
	std::string ticket_;
	bool done_ = false; // worker の待ち行列の中だけで触る
};

} // namespace cr::app::front

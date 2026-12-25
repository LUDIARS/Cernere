// Domain: websocket-transport
// @spec WebSocket プロトコル / 経路 1: `/auth` (ユーザ WS)
#pragma once
// /auth WebSocket の 1 接続 (ws/handler.ts と ws/guest.ts)。app/ の外からは使わない。
// Thread-safety: thread-compatible (deliver / close はどのスレッドからでも呼べる。
// id_ は worker の待ち行列の中だけ、タイマーはタイマーの strand の中だけで触る)。

#include <memory>
#include <optional>
#include <string>

#include <boost/asio/steady_timer.hpp>

#include "app/session_registry.hpp"
#include "app/ws_chain_link.hpp"
#include "app/ws_channel.hpp"
#include "core/ws_protocol.hpp"

namespace cr::app::front {

class WsSession final : public WsChannel, public SessionSink {
public:
	struct Identity {
		std::string user_id;
		std::string session_id;
		bool is_guest = false;
		std::optional<std::string> guest_source; // ゲスト枠を取った接続元 (閉じるときに返す)
		std::optional<std::string> ip;
	};

	/** 認証の結果 (無ければゲスト) を受け取る (接続を開くのは open)。 */
	WsSession(std::shared_ptr<WsServer::Impl> server, Identity identity);

	// SessionSink: 他のセッションからのイベント (relay など)。届ける直前にセッションを再検証する。
	void deliver(Json message) override;
	void close(int code, const std::string& reason) override;

private:
	void on_not_opened() override;
	void cancel_timers() override;
	void on_open_task() override;
	void on_close_task() override;
	// 受信 (worker)。
	void handle_text(const std::string& text) override;

	void arm_ping();
	/** sessionIsActive: Redis のセッションが同じ利用者のものか。違えば削除して 1008。DB 障害は投げる。 */
	bool session_is_active();

	/** ws/guest.ts handleGuestAuthCommand。どの操作も断る (ログインはパスキーの HTTP だけ)。 */
	void handle_guest_auth(const core::ws::ClientMessage& msg);

	void handle_module_request(const core::ws::ClientMessage& msg);
	void handle_relay(const core::ws::ClientMessage& msg);
	/** チェーンの続きの読み取りと取り消し。ほかの知らないメッセージは読み飛ばす。 */
	void handle_chain(const std::string& text);
	/** チェーンの答えと続きを並べる。届ける直前にセッションを再検証し、確かめられなければ接続を切る (画面は読み直せる)。 */
	void deliver_chain(std::string message);
	/**
	 * 連携しているアカウントのセッションも同じ利用者として届ける (account-federation §3)。
	 * Node 版 (handler.ts) と同じく subject は serviceSubjectId、宛先は accountIdsForSubjectOrUser:
	 *   - 連携に属していれば、その連携の番号と全メンバー
	 *   - 属していなくても、自分の id が連携の番号のまま残っていれば (外れた founder) その連携の全メンバー
	 *   - どちらでもなければ自分だけ
	 */
	RelayGroup relay_group(const std::string& user_id);

	boost::asio::steady_timer ping_timer_;
	boost::asio::steady_timer guest_timer_;
	// 開いた後は変えない。guest_source だけは worker の待ち行列の中で返す。
	Identity id_;
	std::unique_ptr<chain::ScreenLink> chains_; // 最初に使ったときに作る (処理待ち行列の中だけで触る)
};

} // namespace cr::app::front

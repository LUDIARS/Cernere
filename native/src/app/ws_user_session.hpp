#pragma once
// /auth WebSocket の 1 接続 (ws/handler.ts と ws/guest.ts)。app/ の外からは使わない。
// Thread-safety: thread-compatible (deliver / close はどのスレッドからでも呼べる。
// id_ は worker の待ち行列の中だけ、タイマーは接続の strand の中だけで触る。promoted_ は atomic)。

#include <atomic>
#include <exception>
#include <memory>
#include <optional>
#include <string>

#include <boost/asio/steady_timer.hpp>

#include "app/session_registry.hpp"
#include "app/ws_channel.hpp"
#include "core/ws_protocol.hpp"

namespace cr::app::front {

class WsSession final : public WsChannel, public SessionSink {
public:
	struct Identity {
		std::string user_id;
		std::string session_id;
		bool is_guest = false;
		std::optional<std::string> guest_source; // ゲスト枠を取った接続元 (閉じる・昇格で返す)
		std::optional<std::string> ip;
	};

	WsSession(std::shared_ptr<WsServer::Impl> server, std::unique_ptr<ConnectionSlot> slot, boost::beast::tcp_stream&& stream,
	          Identity identity);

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

	/**
	 * ws/guest.ts handleGuestAuthCommand + handler.ts の昇格。mfa-verify が通れば新しいセッションを作り、
	 * 同じ接続のまま認証済みにする (authenticated)。失敗は auth_error。
	 */
	void handle_guest_auth(const core::ws::ClientMessage& msg);
	Json guest_auth_command(const std::string& action, const Json& payload);
	/** Node 版は err.message をそのまま返す。ここでは業務エラーの文言だけ返し、DB などの内部の文言は伏せる (PORTING.md §4)。 */
	std::string guest_error_message(const std::exception& e) const;

	void handle_module_request(const core::ws::ClientMessage& msg);
	void handle_relay(const core::ws::ClientMessage& msg);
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
	// worker の待ち行列の中だけで触る (待ち行列の mutex が順序を作る)。
	Identity id_;
	// guest_timer_ (strand) からも読むので atomic。
	std::atomic<bool> promoted_{false};
};

} // namespace cr::app::front

// Domain: session-lifecycle
// @spec Cernere セキュリティ設計書 / 2. 認証アーキテクチャ / 2.2 常時接続による継続的検証
#pragma once
// このプロセスで開いている /auth WS のセッション表 (server/src/ws/session-registry.ts)。
// ソケットは SessionSink として持ち、送信・切断はソケット側 (ws_server) が自分の strand で行う。

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "core/ws_protocol.hpp"

namespace cr::app {

using Json = lapilli::json::Json;

class SessionSink {
public:
	virtual ~SessionSink() = default;
	/**
	 * イベント (relayed / event / state_changed) を送る。届ける直前にソケット側でセッションを再検証する
	 * (session-registry.ts の send と同じ)。閉じていれば捨てる。どのスレッドから呼んでもよい。
	 */
	virtual void deliver(Json message) = 0;
	/** 1008 等で閉じる。どのスレッドから呼んでもよい。 */
	virtual void close(int code, const std::string& reason) = 0;
};

/** relay の届け先になる同じ利用者のアカウント群 (連携していなければ自分だけ)。 */
struct RelayGroup {
	std::string subject;
	std::vector<std::string> account_ids;
};

// Thread-safety: thread-safe。送信と切断は lock の外で行うので、SessionSink の中から登録簿を呼んでよい。
class SessionRegistry {
public:
	void register_session(const std::string& session_id, const std::string& user_id, std::shared_ptr<SessionSink> sink);
	void unregister(const std::string& session_id);
	[[nodiscard]] bool is_online(const std::string& user_id) const;
	[[nodiscard]] std::vector<std::string> online_user_ids() const;
	[[nodiscard]] std::size_t size() const;
	void send_to(const std::string& session_id, const Json& message);
	void send_to_user(const std::string& user_id, const Json& message);
	void close_user(const std::string& user_id, const std::string& reason);
	/** close_user のたびに、その人の接続の有無によらず呼ぶ (画面から始めた仕事を止める)。待ち受けの前に 1 回だけ入れる。 */
	void on_user_closed(std::function<void(const std::string& user_id)> notify) { user_closed_ = std::move(notify); }

	/**
	 * relay は同じ利用者 (と連携アカウント) のセッションにだけ届ける。宛先が範囲外なら false で、何も送らない。
	 * 送り主のセッションには届けない。
	 */
	bool relay(const std::string& from_session, const std::string& from_user, const core::ws::RelayTarget& target,
	           const Json& payload, const RelayGroup& group);

private:
	struct Entry {
		std::string user_id;
		std::shared_ptr<SessionSink> sink;
	};
	std::vector<std::shared_ptr<SessionSink>> sinks_for_user_locked(const std::string& user_id) const;

	std::function<void(const std::string& user_id)> user_closed_;
	mutable std::mutex mu_;
	std::map<std::string, Entry> sessions_;
	std::map<std::string, std::set<std::string>> user_sessions_;
};

} // namespace cr::app

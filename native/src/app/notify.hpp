// Domain: login-notification
// @implements SPEC-LOGIN-ALERT
#pragma once
// ログイン通知の文面と配送 (server/src/notify/)。
//
// 出来事は起こした処理と同じ transaction で security_events と notification_outbox に積まれる (security_event.hpp)。
// ここはその行を借りて送る側で、送信の失敗が元の処理を止めることはない。

#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

#include "app/mfa.hpp"
#include "app/outbound.hpp"

namespace cr::app {
class SessionRegistry;
} // namespace cr::app

namespace cr::app::notify {

/** permanent は宛先側の事情で、待っても直らない失敗。retry_after_ms は相手が指定した待ち時間 (無ければ 0)。 */
class DeliveryError : public std::runtime_error {
public:
	DeliveryError(const std::string& message, bool permanent, std::int64_t retry_after_ms = 0, std::string kind = {})
	    : std::runtime_error(message), permanent(permanent), retry_after_ms(retry_after_ms), kind(!kind.empty() ? std::move(kind) : permanent ? "refused" : "unreachable") {}
	const bool permanent;
	const std::int64_t retry_after_ms;
	/** 段の失敗の理由: refused、rate-limited、unreachable。 */
	const std::string kind;
};

struct Event {
	std::string id;
	std::string kind;
	std::string severity;
	Json detail = Json::object();
	std::int64_t created_at = 0; // ミリ秒
};

/** Discord へ送る本文。端末の概略など送信者が偽れる部分だけを無害化する。 */
std::string render_alert(const Event& event, const std::string& frontend_url);
std::string render_verification(const std::string& code);
std::string escape_discord(std::string_view text);
/** 失敗 attempts 回目の後の待ち時間。random は 0〜1。 */
std::int64_t backoff_ms(int attempts, double random);

/** 送り先と手段。通信は Outbound。参照先はサーバが動いている間ずっと生きていること。 */
struct Notifier {
	io::Database& db;
	const Config& config;
	/** 接続中のセッションへの即時表示。無ければ何もしない。 */
	SessionRegistry* registry = nullptr;
	Outbound fetch{};
};

/** DM の相手を開き、その channel の番号を返す。 */
std::string open_discord_dm(const Config& config, const Outbound& fetch, const std::string& discord_user_id);
void post_discord_dm(const Config& config, const Outbound& fetch, const std::string& channel, const std::string& text);
void send_discord_dm(const Config& config, const Outbound& fetch, const std::string& discord_user_id, const std::string& text);
/** 配送待ちを最大 20 行借りて送る。借りた行数を返す。複数のプロセスが同時に動かしても同じ行を掴まない。 */
std::size_t drain_outbox(const Notifier& n);
/** since より後に増えた未決の利用申請があれば、未決の総数を有効な admin に知らせる。知らせた admin の数。 */
std::size_t send_access_request_digest(io::Database& db, std::int64_t since_ms);

} // namespace cr::app::notify

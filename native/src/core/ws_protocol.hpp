// Domain: websocket-transport
// @spec WebSocket プロトコル / 共通メッセージ型
#pragma once
// /auth WebSocket のメッセージ (server/src/ws/protocol.ts) と、upgrade 時の資格情報の読み取り
// (app.ts の parseWsAuthProtocol)。

#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "lapilli/json.hpp"

namespace cr::core::ws {

using Json = lapilli::json::Json;

/** Sec-WebSocket-Protocol の "bearer, <jwt>" / "session, <id>" / "ticket, <t>"。echo は最初に認識したスキーム名だけ。 */
struct AuthProtocol {
	std::map<std::string, std::string> creds;
	std::optional<std::string> echo;
};
AuthProtocol parse_auth_protocol(std::string_view header);

/** RelayTarget: "broadcast" | {user} | {session}。 */
struct RelayTarget {
	enum class Kind { broadcast, user, session } kind = Kind::broadcast;
	std::string id;
};

/** ClientMessage。type が既知で形が違うものは invalid_message (Node 版は形を見ずに進んでいた所を厳しくした: PORTING.md §4)。 */
struct ClientMessage {
	enum class Type { pong, module_request, relay, unknown } type = Type::unknown;
	double ts = 0;                         // pong
	std::string module, action;            // module_request
	Json payload;                          // module_request / relay (無ければ null)
	std::optional<std::string> action_proof;
	RelayTarget target;                    // relay
};

/** 1 フレームを読む。JSON として読めない・既知の type で形が違うなら nullopt (= invalid_message)。type が不明なら Type::unknown (無視する: Node 版と同じ)。 */
std::optional<ClientMessage> parse_client_message(std::string_view text, std::size_t max_bytes);

/** ServerMessage の組み立て (キー順は Node 版の JSON.stringify と同じ)。 */
Json error_message(std::string_view code, std::string_view message);
Json ping_message(std::int64_t ts_secs);
Json module_response(std::string_view module, std::string_view action, Json payload);
Json relayed_message(std::string_view from_session, Json payload);
Json connected_message(std::string_view session_id, Json user_state);
Json guest_connected_message(std::string_view session_id);

} // namespace cr::core::ws

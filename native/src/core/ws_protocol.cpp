// Domain: websocket-transport
// @spec WebSocket プロトコル / 共通メッセージ型
#include "core/ws_protocol.hpp"

#include "lapilli/text.hpp"

namespace cr::core::ws {

AuthProtocol parse_auth_protocol(std::string_view header) {
	AuthProtocol out;
	std::vector<std::string> parts;
	for (const auto& raw : lapilli::text::split(header, ',')) {
		std::string part = lapilli::text::js_trim(raw);
		if (!part.empty()) parts.push_back(std::move(part));
	}
	for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
		const std::string& scheme = parts[i];
		const std::string& value = parts[i + 1];
		if ((scheme == "bearer" || scheme == "session" || scheme == "ticket") && !value.empty() &&
		    out.creds.find(scheme) == out.creds.end()) {
			out.creds.emplace(scheme, value);
			if (!out.echo) out.echo = scheme;
		}
	}
	return out;
}

std::optional<ClientMessage> parse_client_message(std::string_view text, std::size_t max_bytes) {
	lapilli::json::JsonLimits limits;
	limits.max_bytes = max_bytes;
	limits.max_depth = 64;
	auto doc = lapilli::json::try_parse(text, limits);
	if (!doc) return std::nullopt;
	ClientMessage msg;
	if (!doc->is_object()) return msg;
	const auto type = doc->find("type");
	if (type == doc->end() || !type->is_string()) return msg;
	const auto& t = type->get_ref<const std::string&>();
	if (t == "pong") {
		const auto ts = doc->find("ts");
		if (ts == doc->end() || !ts->is_number()) return std::nullopt;
		msg.ts = lapilli::json::js_number_value(*ts);
		msg.type = ClientMessage::Type::pong;
	} else if (t == "module_request") {
		const auto module = doc->find("module");
		const auto action = doc->find("action");
		if (module == doc->end() || action == doc->end() || !module->is_string() || !action->is_string()) return std::nullopt;
		msg.module = module->get<std::string>();
		if (msg.module == "delegation") {
			try {
				(void)lapilli::json::parse_strict(text, {{16384, 128, 8}});
			} catch (const std::exception&) {
				return std::nullopt;
			}
		}
		msg.action = action->get<std::string>();
		if (const auto payload = doc->find("payload"); payload != doc->end()) msg.payload = *payload;
		if (const auto proof = doc->find("action_proof"); proof != doc->end() && proof->is_string()) {
			msg.action_proof = proof->get<std::string>();
		}
		msg.type = ClientMessage::Type::module_request;
	} else if (t == "relay") {
		const auto target = doc->find("target");
		if (target == doc->end()) return std::nullopt;
		if (target->is_string() && target->get_ref<const std::string&>() == "broadcast") {
			msg.target.kind = RelayTarget::Kind::broadcast;
		} else if (target->is_object() && target->contains("user") && (*target)["user"].is_string()) {
			msg.target = {RelayTarget::Kind::user, (*target)["user"].get<std::string>()};
		} else if (target->is_object() && target->contains("session") && (*target)["session"].is_string()) {
			msg.target = {RelayTarget::Kind::session, (*target)["session"].get<std::string>()};
		} else {
			return std::nullopt;
		}
		if (const auto payload = doc->find("payload"); payload != doc->end()) msg.payload = *payload;
		msg.type = ClientMessage::Type::relay;
	}
	return msg;
}

Json error_message(std::string_view code, std::string_view message) {
	Json j = Json::object();
	j["type"] = "error";
	j["code"] = std::string(code);
	j["message"] = std::string(message);
	return j;
}

Json ping_message(std::int64_t ts_secs) {
	Json j = Json::object();
	j["type"] = "ping";
	j["ts"] = ts_secs;
	return j;
}

Json module_response(std::string_view module, std::string_view action, Json payload) {
	Json j = Json::object();
	j["type"] = "module_response";
	j["module"] = std::string(module);
	j["action"] = std::string(action);
	j["payload"] = std::move(payload);
	return j;
}

Json relayed_message(std::string_view from_session, Json payload) {
	Json j = Json::object();
	j["type"] = "relayed";
	j["from_session"] = std::string(from_session);
	j["payload"] = std::move(payload);
	return j;
}

Json connected_message(std::string_view session_id, Json user_state) {
	Json j = Json::object();
	j["type"] = "connected";
	j["session_id"] = std::string(session_id);
	j["user_state"] = std::move(user_state);
	return j;
}

Json guest_connected_message(std::string_view session_id) {
	Json j = Json::object();
	j["type"] = "guest_connected";
	j["session_id"] = std::string(session_id);
	return j;
}

} // namespace cr::core::ws

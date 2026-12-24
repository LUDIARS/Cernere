// Domain: websocket-transport
// core/ws_protocol: サブプロトコルの資格情報 (app.ts parseWsAuthProtocol) とメッセージの形。

#include "core/ws_protocol.hpp"
#include "lapilli/test/check.hpp"

namespace ws = cr::core::ws;

LAPILLI_TEST("auth protocol: scheme/value pairs, echo only the first recognised scheme") {
	const auto p = ws::parse_auth_protocol("bearer, tok.en.x, session, sid-1");
	LAPILLI_CHECK(p.creds.at("bearer") == "tok.en.x");
	LAPILLI_CHECK(p.creds.at("session") == "sid-1");
	LAPILLI_CHECK(p.echo == std::optional<std::string>("bearer"));
}

LAPILLI_TEST("auth protocol: unknown schemes, empty and missing values") {
	LAPILLI_CHECK(ws::parse_auth_protocol("").creds.empty());
	LAPILLI_CHECK(!ws::parse_auth_protocol("foo, bar").echo);
	LAPILLI_CHECK(ws::parse_auth_protocol("bearer").creds.empty());
	const auto p = ws::parse_auth_protocol("foo, session, abc, session, def");
	LAPILLI_CHECK(p.creds.at("session") == "abc");
	LAPILLI_CHECK(p.echo == std::optional<std::string>("session"));
}

LAPILLI_TEST("client messages") {
	auto pong = ws::parse_client_message(R"({"type":"pong","ts":12})", 1024);
	LAPILLI_CHECK(pong && pong->type == ws::ClientMessage::Type::pong && pong->ts == 12);
	auto req = ws::parse_client_message(R"({"type":"module_request","module":"profile","action":"get","payload":{"a":1},"action_proof":"p"})", 1024);
	LAPILLI_CHECK(req && req->type == ws::ClientMessage::Type::module_request);
	LAPILLI_CHECK_EQ(req->module, std::string("profile"));
	LAPILLI_CHECK(req->payload["a"] == 1);
	LAPILLI_CHECK(req->action_proof == std::optional<std::string>("p"));
	auto no_payload = ws::parse_client_message(R"({"type":"module_request","module":"m","action":"a"})", 1024);
	LAPILLI_CHECK(no_payload && no_payload->payload.is_null());
}

LAPILLI_TEST("relay targets") {
	auto b = ws::parse_client_message(R"({"type":"relay","target":"broadcast","payload":1})", 1024);
	LAPILLI_CHECK(b && b->target.kind == ws::RelayTarget::Kind::broadcast);
	auto u = ws::parse_client_message(R"({"type":"relay","target":{"user":"u1"},"payload":{}})", 1024);
	LAPILLI_CHECK(u && u->target.kind == ws::RelayTarget::Kind::user && u->target.id == "u1");
	auto s = ws::parse_client_message(R"({"type":"relay","target":{"session":"s1"}})", 1024);
	LAPILLI_CHECK(s && s->target.kind == ws::RelayTarget::Kind::session && s->target.id == "s1");
	LAPILLI_CHECK(!ws::parse_client_message(R"({"type":"relay","target":"everyone"})", 1024));
	LAPILLI_CHECK(!ws::parse_client_message(R"({"type":"relay","target":{"user":5}})", 1024));
}

LAPILLI_TEST("invalid and unknown messages") {
	LAPILLI_CHECK(!ws::parse_client_message("not json", 1024));
	LAPILLI_CHECK(!ws::parse_client_message(R"({"type":"module_request","module":1,"action":"a"})", 1024));
	LAPILLI_CHECK(!ws::parse_client_message(R"({"type":"pong"})", 1024));
	// 上限を超えるものは読まない。
	LAPILLI_CHECK(!ws::parse_client_message(std::string(R"({"type":"pong","ts":1,"pad":")") + std::string(2000, 'x') + "\"}", 1024));
	auto unknown = ws::parse_client_message(R"({"type":"hello"})", 1024);
	LAPILLI_CHECK(unknown && unknown->type == ws::ClientMessage::Type::unknown);
	auto array = ws::parse_client_message("[1,2]", 1024);
	LAPILLI_CHECK(array && array->type == ws::ClientMessage::Type::unknown);
}

LAPILLI_TEST("server messages keep the Node key order") {
	LAPILLI_CHECK_EQ(lapilli::json::stringify(ws::error_message("command_error", "boom")),
	                 std::string(R"({"type":"error","code":"command_error","message":"boom"})"));
	LAPILLI_CHECK_EQ(lapilli::json::stringify(ws::module_response("profile", "get", ws::Json{{"a", 1}})),
	                 std::string(R"({"type":"module_response","module":"profile","action":"get","payload":{"a":1}})"));
	LAPILLI_CHECK_EQ(lapilli::json::stringify(ws::relayed_message("s1", 5)), std::string(R"({"type":"relayed","from_session":"s1","payload":5})"));
	LAPILLI_CHECK_EQ(lapilli::json::stringify(ws::ping_message(7)), std::string(R"({"type":"ping","ts":7})"));
}

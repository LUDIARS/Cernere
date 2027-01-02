// Domain: native-live-verification
#pragma once

#include <boost/beast/websocket.hpp>

#include "app/service_connect.hpp"
#include "core/openssl_bytes.hpp"
#include "live_link_world.hpp"
#include "wire/delegation.hpp"
#include "wire/service_book.hpp"

namespace cr::test::lab {
using wire::delegation::Authority;
using wire::delegation::Policy;

using namespace lapilli::crypto;
inline const bool personal = env_or_empty("CR_TEST_DELEGATION_PERSONAL") == "1";
inline const std::string tenant = personal ? admin : app::random_uuid();
inline const std::string registration = personal ? "personal" : tenant;
inline const std::string host = "cc.example.test";
inline const std::string project = app::connect::project_key(*app::connect::find_kind("concordia"), host);

inline Policy policy() {
	return {"sender", stage().keys["sender"].fingerprint, "beta", stage().keys["beta"].fingerprint,
	        "site", "runner", "provider", "model", 7, 100, 3, "profile", "project", "contract", "synthetic", "JPY", "sample", "actor", "sender-a",
	        {{"nexus:connect", {101,1}}, {"nexus:read", {102,1}}, {"nexus:delegate", {103,1}}}};
}

inline std::unique_ptr<Authority> authority;

inline void prepare(World& w) {
	prepare_link(w);
	w.config.connect_domain = "example.test";
	w.config.oidc_issuer = frontend;
	w.config.rp_id = "id.example.test";
	w.config.webauthn_origins = {frontend};
	w.config.connect_owner = app::Config::ConnectOwner{frontend, admin, registration, host};
	if (!personal) {
		w.db.query("INSERT INTO organizations(id,name,slug,created_by) VALUES($1,'Lab','lab',$2)", {tenant, admin});
		w.db.query("INSERT INTO organization_members(organization_id,user_id,role) VALUES($1,$2,'owner')", {tenant, admin});
	}
	w.db.query("INSERT INTO concordia_registration_reservation(project_key,issuer,owner_id,tenant,host) VALUES($1,$2,$3,$4,$5)",
	           {project, frontend, admin, registration, host});
	for (const std::string name : {"sender", "beta"}) {
		Json data{{"service_scopes", Json::array({"schedule:read"})}};
		if (name == "sender") data.update(Json{{"connected_host", host}, {"operator_tenant", registration}});
		w.db.query("INSERT INTO managed_projects(key,storage_slug,name,client_id,client_secret_hash,schema_definition) "
		           "VALUES($1,$2,$2,$3,$4,$5::jsonb)",
		           {name == "sender" ? project : name, name, "client-" + name, core::bcrypt::hash(secret, 4), data.dump()});
	}
	const auto trusted = policy();
	const Json settings{{"v","cc.business.v2"}, {"service",trusted.sender}, {"peerKey",trusted.sender_key},
	                    {"recipient",trusted.audience}, {"recipientKey",trusted.receiver_key}, {"site",trusted.site},
	                    {"runner",trusted.runner}, {"provider",trusted.provider}, {"model",trusted.model},
	                    {"revision",trusted.consent_version}, {"maxMicros",trusted.budget_micros}, {"maxUses",trusted.max_uses},
	                    {"profile",trusted.profile}, {"project",trusted.project}, {"contract",trusted.contract},
	                    {"dataClass",trusted.data_class}, {"currency",trusted.currency}, {"resource",trusted.resource},
	                    {"actor",trusted.actor}, {"senderId",trusted.sender_id},
	                    {"operations", {{"nexus:connect",{{"operation",101},{"version",1}}},
	                                    {"nexus:read",{{"operation",102},{"version",1}}},
	                                    {"nexus:delegate",{{"operation",103},{"version",1}}}}}};
	const auto configured = [&](const std::optional<std::string>& raw) {
		return wire::delegation::configured([&](const std::string& name) {
			return name == "CERNERE_DELEGATION_POLICY" ? raw : std::nullopt;
		}, w.db, *w.sessions, w.config);
	};
	LAPILLI_CHECK(!configured(std::nullopt));
	auto invalid = settings;
	invalid["maxUses"] = 1.5;
	for (const auto& bad : {std::string{}, invalid.dump(), "{\"revision\":7," + settings.dump().substr(1),
	                        "{\"extra\":1," + settings.dump().substr(1)}) {
		bool denied = false;
		try { (void)configured(bad); } catch (const core::ConfigError&) { denied = true; }
		LAPILLI_CHECK(denied);
	}
	authority = configured(settings.dump());
	authority->register_owner_commands(*w.dispatcher);
	authority->register_project_commands(w.project_dispatcher);
	stage().db = std::make_unique<Breakable>(w.db);
}

// Ct test adapter. No public operation number, service endpoint or transferred connection handle.
// The handler confirms that Ct executed its own verify/execute/write lifecycle.
struct Gateway {
	std::mutex mutex;
	std::map<std::string, Authority::Peer> peers;
	portus::ServiceTrust trust{wire::own_service};
	std::unique_ptr<celeritas::Node> node;
	Gateway() {
		auto& w = world();
		LAPILLI_CHECK(trust.replace(wire::ServiceBook::load(w.db).own(w.config.paseto->verify_keys)));
		celeritas::NodeOptions options;
		options.service = wire::own_service;
		options.local_name = local_name("lab-cr");
		options.remote = celeritas::RemoteListener{.address = "127.0.0.1"};
		options.identity = {.certificate_pem = stage().own.certificate, .private_key_pem = stage().own.private_pem};
		options.peer_check = [this](const celeritas::PeerKey& key) { return trust.service_for_key(key.sha256); };
		options.verify = [this](const celeritas::Credentials& c) -> std::optional<celeritas::Caller> {
			auto peer = authority->authenticate(c);
			if (c.operation == hello + 1) return authority->caller(peer, c.subject_auth);
			if (!c.subject_auth.empty()) return std::nullopt;
			const std::lock_guard lock(mutex);
			peers.insert_or_assign(c.connected_service, peer);
			return celeritas::Caller{.service = c.connected_service};
		};
		celeritas::Operation op;
		op.number = hello;
		op.contract_versions = {1};
		op.errors = {.version_unsupported=0x7f01, .unauthenticated=0x7f02, .busy=0x7f03, .unavailable=0x7f04};
		op.handle = [](celeritas::Request&&, const celeritas::Reply& reply) { reply.finish(encoded(Fields::object())); };
		options.operations.push_back(op);
		op.number++;
		op.requires_subject = true;
		options.operations.push_back(op);
		node = celeritas::Node::start(std::move(options)).node;
		if (!node) throw std::runtime_error("Lab gateway start failed");
	}
	~Gateway() { node->stop(); }
};

struct Client {
	std::unique_ptr<celeritas::Node> node;
	Gateway& gateway;
	std::string service, token;
	Client(Gateway& target, std::string name, const std::string& auth)
	    : gateway(target), service(std::move(name)), token(auth) {
		const auto& key = stage().keys.at(service);
		celeritas::NodeOptions options;
		options.service = service;
		options.local_name = "lab-" + app::random_uuid();
		options.identity = {.certificate_pem = key.certificate, .private_key_pem = key.private_pem};
		options.peer_check = [](const celeritas::PeerKey& peer) -> std::optional<std::string> {
			if (peer.sha256 == stage().own.fingerprint) return wire::own_service;
			return std::nullopt;
		};
		options.verify = [](const celeritas::Credentials&) { return std::nullopt; };
		node = celeritas::Node::start(std::move(options)).node;
		if (!node) throw std::runtime_error("Lab client start failed");
		static_cast<void>(node->peer({.service = wire::own_service,
		                              .url = "wss://127.0.0.1:" + std::to_string(gateway.node->remote_port()), .local = false}));
	}
	~Client() { node->stop(); }
	bool call(const std::string& subject = {}) {
		return node->peer({.service = wire::own_service}).call(
		    {.operation = static_cast<std::uint16_t>(hello + !subject.empty()), .contract_version = 1,
		     .service_auth = token, .subject_auth = subject, .params = encoded(Fields::object())}, 5s).body.has_value();
	}
	Authority::Peer join() {
		if (!call()) throw std::runtime_error("Service authentication failed");
		const std::lock_guard lock(gateway.mutex);
		return gateway.peers.at(service);
	}
};

struct Browser {
	asio::io_context io;
	beast::websocket::stream<tcp::socket> ws{io};
	std::string seed = random_bytes(32), credential = base64url_encode(random_bytes(32)), token, session;
	Json post(const std::string& path, const Json& payload) const {
		Headers headers{{"Content-Type", "application/json"}, {"Origin", frontend}};
		if (!token.empty()) headers.emplace_back("Authorization", "Bearer " + token);
		auto r = request(http::verb::post, "/api/auth/" + path, headers, payload.dump());
		if (r.status != 200) throw std::runtime_error(path + " HTTP " + std::to_string(r.status));
		return r.body;
	}
	Json assertion(const Json& begin) const {
		const auto& origin = frontend;
		const auto& w = world();
		const auto& source = origin;
		const bool uv = true;
		auto client = Json{{"type", "webauthn.get"}, {"origin", source},
		                   {"challenge", begin.at("options").at("challenge")}}.dump();
		auto data = sha256_raw(w.config.rp_id) + std::string(1, uv ? '\x05' : '\x01') + std::string(4, '\0');
		auto message = data + sha256_raw(client);
		std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
		    EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, core::openssl_bytes(std::string_view(seed)), seed.size()),
		    EVP_PKEY_free);
		std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
		std::string signature(64, '\0');
		auto len = signature.size();
		LAPILLI_CHECK(key && ctx && EVP_DigestSignInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) == 1);
		LAPILLI_CHECK(EVP_DigestSign(ctx.get(), core::openssl_bytes(signature), &len,
		                             core::openssl_bytes(std::string_view(message)), message.size()) == 1);
		return Json{{"id", credential}, {"rawId", credential}, {"type", "public-key"},
		            {"response", {{"clientDataJSON", base64url_encode(client)}, {"authenticatorData", base64url_encode(data)},
		                          {"signature", base64url_encode(signature)}}}};
	}
	Json read() {
		for (;;) {
			beast::flat_buffer buf;
			ws.read(buf);
			auto packet = Json::parse(beast::buffers_to_string(buf.data()));
			if (packet.at("type") != "ping") return packet;
			ws.write(asio::buffer(Json{{"type","pong"},{"ts",packet.at("ts")}}.dump()));
		}
	}
	Browser() {
		auto& w = world();
		const auto cose = "a4010103272006215820" + to_hex(core::paseto::ed25519_public_from_seed(seed));
		w.db.query("INSERT INTO passkeys(id,user_id,credential_id,public_key) VALUES($1,$2,$3,decode($4,'hex'))",
		           {app::random_uuid(), admin, credential, cose});
		const auto login = post("passkey/login-begin", Json::object());
		token = post("passkey/login-finish", {{"challengeOwner", login.at("challengeOwner")}, {"response", assertion(login)}}).at("accessToken");
		ws.next_layer().connect({asio::ip::make_address("127.0.0.1"), w.port});
		ws.set_option(beast::websocket::stream_base::decorator([this](beast::websocket::request_type& req) {
			req.set(http::field::sec_websocket_protocol, "bearer, " + token);
		}));
		ws.handshake("127.0.0.1", "/auth");
		session = read().at("session_id");
	}
	Json send(const std::string& action, const Json& payload, const std::string& proof = {}) {
		ws.write(asio::buffer(Json{{"type", "module_request"}, {"module", "delegation"}, {"action", action},
		                           {"payload", payload}, {"action_proof", proof}, {"request_id", 1}}.dump()));
		return read();
	}
	std::string login_code(const std::string& verifier) {
		const Json body{{"service","concordia"}, {"host",host}, {"codeChallenge",base64url_encode(sha256_raw(verifier))},
		                {"clientId","client-sender"}};
		ws.write(asio::buffer(Json{{"type","module_request"}, {"module","service_connect"}, {"action","login"},
		                           {"payload",body}, {"request_id",2}}.dump()));
		return read().at("payload").at("code").get<std::string>();
	}
	std::string consent(const Authority::Peer& peer, const std::string& scope = "nexus:delegate") {
		return consent(peer.id(), scope);
	}
	std::string consent(const std::string& connection, const std::string& scope) {
		auto preview = send("preview", {{"connectionId", connection}, {"scope", scope}});
		if (!preview.contains("payload")) throw std::runtime_error("Preview denied");
		auto terms = preview.at("payload");
		LAPILLI_CHECK(terms.at("terms").at("tenantId") == tenant && terms.at("terms").at("scope") == scope);
		const Json confirm{{"resource", terms.at("resource")}};
		LAPILLI_CHECK(send("approve", confirm).contains("code"));
		auto begin = post("action/begin", {{"sessionId", session}, {"action", "delegation.approve"}, {"resource", terms.at("resource")}});
		auto proof = post("action/finish", {{"ceremonyId", begin.at("ceremonyId")}, {"response", assertion(begin)}}).at("proof").get<std::string>();
		const auto result = send("approve", confirm, proof);
		LAPILLI_CHECK(send("approve", confirm, proof).contains("code"));
		return result.at("payload").at("grantId").get<std::string>();
	}
};

Reply project_login(const Json& credentials) {
	world().redis.command({"DEL", "ratelimit:login:127.0.0.1"});
	return request(http::verb::post, "/api/auth/login", {{"Content-Type", "application/json"}},
	               Json{{"grant_type", "project_credentials"}, {"client_id", credentials.at("clientId")}, {"client_secret", credentials.at("clientSecret")}}.dump());
}
class OperatorSocket {
	asio::io_context io;
	beast::websocket::stream<tcp::socket> socket{io};

public:
	explicit OperatorSocket(const Json& service) {
		const auto login = project_login(service);
		LAPILLI_CHECK_EQ(login.status, 200);
		socket.next_layer().connect({asio::ip::make_address("127.0.0.1"), world().port});
		socket.set_option(beast::websocket::stream_base::decorator([&](beast::websocket::request_type& req) {
			req.set(http::field::sec_websocket_protocol, "bearer, " + login.body.at("accessToken").get<std::string>());
		}));
		socket.handshake("127.0.0.1", "/ws/project");
	}
	void reject_duplicate() {
		socket.write(asio::buffer(std::string(R"({"type":"module_request","module":"operator","action":"grant","payload":{"v":"cc.business.v2","v":"cc.business.v2"}})")));
		for (;;) {
			beast::flat_buffer buffer;
			socket.read(buffer);
			const auto msg = lapilli::json::parse(beast::buffers_to_string(buffer.data()));
			if (msg.at("type") == "ping" || msg.at("type") == "connected") continue;
			LAPILLI_CHECK(msg.at("type") == "error" && msg.at("code") == "invalid_message");
			return;
		}
	}
	std::string failure;
	Json ask(const std::string& action, const Json& body) {
		failure.clear();
		socket.write(asio::buffer(Json{{"type", "module_request"}, {"module", "operator"}, {"action", action}, {"payload", body}, {"request_id", 1}}.dump()));
		while (true) {
			beast::flat_buffer buffer;
			socket.read(buffer);
			const auto msg = lapilli::json::parse(beast::buffers_to_string(buffer.data()));
			if (!msg.contains("request_id")) continue;
			if (msg.at("type") == "module_response") return msg.at("payload");
			LAPILLI_CHECK(msg.at("type") == "error");
			failure = msg.at("error").at("code").get<std::string>();
			return nullptr;
		}
	}
};

} // namespace cr::test::lab

// Domain: service-link
#pragma once
// サービス間の接続の live テストの土台。登録と使い捨ての鍵、Cernere の受け口、サービスの代わり。

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <thread>

#include <openssl/evp.h>
#include <openssl/pem.h>

#include <celeritas/node.hpp>

#include "app/service_keys.hpp"
#include "core/bcrypt.hpp"
#include "live_world.hpp"
#include "portus/cbor.hpp"
#include "portus/service_session.hpp"
#include "portus/service_trust.hpp"
#include "portus/tls_mutual.hpp"
#include "wire/service_link.hpp"

namespace cr::test {

using namespace std::chrono_literals;
using Operation = portus::ServiceLinkOperation;
using Fields = portus::Json;

inline constexpr std::uint16_t hello = 0x7f01; // 試験だけの操作
inline const std::string secret = "a-secret-for-tests-only";

struct KeyPair {
	std::string private_pem, public_pem, certificate, fingerprint;
	KeyPair() {
		const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519"), &EVP_PKEY_free);
		const auto text = [](const auto& write) {
			const std::unique_ptr<BIO, decltype(&BIO_free_all)> bio(BIO_new(BIO_s_mem()), &BIO_free_all);
			write(bio.get());
			std::string out(static_cast<std::size_t>(BIO_pending(bio.get())), '\0');
			BIO_read(bio.get(), out.data(), static_cast<int>(out.size()));
			return out;
		};
		private_pem = text([&](BIO* bio) { PEM_write_bio_PrivateKey(bio, key.get(), nullptr, nullptr, 0, nullptr, nullptr); });
		public_pem = text([&](BIO* bio) { PEM_write_bio_PUBKEY(bio, key.get()); });
		certificate = portus::tls_self_signed(private_pem);
		fingerprint = portus::tls_key_sha256(certificate).value();
	}
};

/** 読めなくできる DB。受け口だけに渡す。 */
class Breakable : public io::Database {
public:
	explicit Breakable(io::Database& real) : real_(real) {}
	io::PgRows query(std::string_view sql, const io::PgParams& params) override {
		if (broken) throw std::runtime_error("the database is away");
		return real_.query(sql, params);
	}
	void transaction(const std::function<void(io::Database& tx)>& fn) override { real_.transaction(fn); }
	void exec_script(std::string_view sql) override { real_.exec_script(sql); }
	std::atomic<bool> broken{false};

private:
	io::Database& real_;
};

inline std::string encoded(const Fields& params) { return portus::cbor_encode(params).bytes.value(); }

inline std::string local_name(const std::string& service) {
	static const std::string run = app::random_uuid();
	return service + "-" + run;
}

struct Stage {
	KeyPair own;
	std::map<std::string, KeyPair> keys;
	std::unique_ptr<Breakable> db;
	std::unique_ptr<wire::ServiceLink> link;

	/** 試験の終わりに受け口を閉じる。プロセスの終わりまで動かすと、先に片付いた静的な値を使ってしまう。 */
	struct Running {
		Running() = default;
		Running(const Running&) = delete;
		Running& operator=(const Running&) = delete;
		~Running();
	};
	[[nodiscard]] Running open(wire::LinkLimits limits = {.look = 20ms, .hold = 300ms, .silence = 2000ms, .stale = 500ms},
	                           wire::delegation::Authority* authority = nullptr) {
		link.reset();
		link = std::make_unique<wire::ServiceLink>(app::AuthDeps{*db, *world().sessions, world().config, &world().projects, &world().registry, &world().external},
		                                           world().project_dispatcher, limits, local_name("cernere"), authority);
		return {};
	}
};
inline Stage& stage() {
	static Stage s;
	return s;
}
inline Stage::Running::~Running() { stage().link.reset(); }

inline Json command(const std::string& action, const Json& payload, const std::string& resource = {}, const std::string& actor = admin) {
	return world().command(actor, "service_link", action, payload, resource);
}
inline std::string register_key(const std::string& project, const KeyPair& key) {
	return command("register_key", Json{{"projectKey", project}, {"publicKeyPem", key.public_pem}}, project).at("id").get<std::string>();
}
inline void allow(const std::string& from, const std::string& to, bool allowed = true) {
	command("allow", Json{{"from", from}, {"to", to}, {"allowed", allowed}}, from + ":" + to);
}

/** 毎回同じ登録から始める: alpha → beta だけを認め、gamma はだれともつながない。 */
inline void reset() {
	auto& db = world().db;
	stage().link.reset();
	db.exec_script("DELETE FROM service_transport_keys; DELETE FROM relay_pairs;");
	world().redis.command({"FLUSHDB"});
	stage().keys.clear();
	for (const std::string name : {"alpha", "beta", "gamma"}) {
		db.query("INSERT INTO managed_projects (key, storage_slug, name, client_id, client_secret_hash, schema_definition) VALUES ($1, $1, $1, $2, $3, $4::jsonb) "
		         "ON CONFLICT (key) DO UPDATE SET client_secret_hash = $3, is_active = true, schema_definition = $4::jsonb",
		         {name, "client-" + name, core::bcrypt::hash(secret, 4), R"({"service_scopes":["schedule:read"]})"});
		register_key(name, stage().keys[name]);
	}
	allow("alpha", "beta");
	stage().db = std::make_unique<Breakable>(db);
}

/** サービスの代わり。各サービスが書くのと同じ組み立てで Cernere につなぐ。 */
class Service {
public:
	Service(std::string name, const KeyPair& key, bool remote = false, const std::string& host = "127.0.0.1")
	    : name_(std::move(name)), key_(key), trust(name_, {.service = "cernere", .keys = {stage().own.fingerprint}}) {
		celeritas::NodeOptions options;
		options.service = name_;
		options.local_name = local_name(name_);
		options.identity = {.certificate_pem = key.certificate, .private_key_pem = key.private_pem};
		options.peer_check = [this](const celeritas::PeerKey& peer) { return trust.service_for_key(peer.sha256); };
		options.verify = [this](const celeritas::Credentials& c) -> std::optional<celeritas::Caller> {
			if (!trust.accepts({c.service_auth, c.connected_service, c.connected_key})) return std::nullopt;
			return celeritas::Caller{.service = c.connected_service};
		};
		celeritas::Operation greet;
		greet.number = hello;
		greet.contract_versions = {1};
		greet.errors = {.version_unsupported = 0x7f01, .unauthenticated = 0x7f02, .busy = 0x7f03, .unavailable = 0x7f04};
		greet.handle = [](celeritas::Request&& request, const celeritas::Reply& reply) {
			reply.finish(encoded(Fields::object({{"hello", request.caller.service}})));
		};
		options.operations.push_back(std::move(greet));
		auto started = celeritas::Node::start(std::move(options));
		if (!started.node) throw std::runtime_error("the test service cannot start: " + started.detail);
		node = std::move(started.node);
		celeritas::PeerAddress address{.service = "cernere", .local_name = local_name("cernere")};
		if (remote) {
			address.local = false;
			address.url = "wss://" + host + ":" + std::to_string(stage().link->remote_port());
		}
		static_cast<void>(node->peer(address));
	}
	~Service() {
		node->stop();
		session.reset();
	}

	celeritas::Answer ask(const std::string& to, std::uint16_t operation, const std::string& auth, const Fields& params, std::uint16_t version = 1) {
		return node->peer({.service = to}).call({.operation = operation, .contract_version = version, .service_auth = auth, .params = encoded(params)}, 5s);
	}
	/** Cernere の操作。成功なら応答、失敗なら "code retryable"。 */
	std::string link(Operation operation, const std::string& auth, const Fields& params, std::uint16_t version = 1) {
		auto answer = ask("cernere", static_cast<std::uint16_t>(operation), auth, params, version);
		if (answer.refused) return std::to_string(answer.refused->code - 0x0500) + (answer.refused->retryable ? " retryable" : "");
		if (!answer.body) return "lost";
		last = *answer.body;
		return "ok";
	}
	std::string open_session() { return link(Operation::open_session, "client-" + name_ + ":" + secret, Fields::object({{"key", key_.fingerprint}})); }

	void start_session() {
		portus::ServiceSessionOptions options;
		options.client_id = "client-" + name_;
		options.client_secret = secret;
		options.key_sha256 = key_.fingerprint;
		options.call = [this](Operation operation, const std::string& auth, const Fields& params, std::chrono::milliseconds wait) -> portus::ServiceLinkAnswer {
			auto answer = node->peer({.service = "cernere"})
			                  .call({.operation = static_cast<std::uint16_t>(operation), .contract_version = portus::kServiceLinkVersion, .service_auth = auth,
			                         .params = encoded(params)},
			                        wait);
			return {answer.body, answer.refused ? answer.refused->message : answer.reason};
		};
		options.changed = [this] { node->recheck_peers(); };
		options.cut = [this] { ++cuts; };
		options.retry_first = 20ms;
		options.retry_most = 100ms;
		session = std::make_unique<portus::ServiceSession>(trust, std::move(options));
		session->start();
	}
	/** to の hello を呼んだ結果。 */
	std::string greet(const std::string& to) {
		const auto token = session->token_for(to);
		return token ? greet_with(to, *token) : "no credential";
	}
	std::string greet_with(const std::string& to, const std::string& token) {
		static_cast<void>(node->peer({.service = to, .local_name = local_name(to)}));
		const auto answer = ask(to, hello, token, Fields::object());
		if (answer.body) return answer.body->at("hello").as_string();
		return answer.refused ? "refused" : "lost";
	}

private:
	std::string name_;
	const KeyPair& key_;

public:
	portus::ServiceTrust trust;
	std::unique_ptr<celeritas::Node> node;
	std::unique_ptr<portus::ServiceSession> session;
	std::atomic<int> cuts{0};
	Fields last;
};

inline bool wait_until(const std::function<bool()>& done, std::chrono::milliseconds limit = 10s) {
	const auto end = std::chrono::steady_clock::now() + limit;
	while (!done()) {
		if (std::chrono::steady_clock::now() > end) return false;
		std::this_thread::sleep_for(5ms);
	}
	return true;
}

/** World の prepare。使い捨ての鍵で受け口を開ける設定にする。 */
inline void prepare_link(World& self) {
	const auto seed = lapilli::crypto::random_bytes(32);
	const auto key = core::paseto::ed25519_public_from_seed(seed);
	self.config.paseto = core::paseto::Keyset{"v1", seed, key, {{"v1", key, true}}};
	self.config.service_link = app::ServiceLinkConfig{.private_key_pem = stage().own.private_pem, .port = 0};
	self.config.listen_hosts = {"127.0.0.1"};
	app::service_keys::register_commands(*self.dispatcher);
}

} // namespace cr::test

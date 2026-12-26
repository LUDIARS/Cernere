// Domain: service-link
// サービス間の接続の受け口を端から端まで (実際の Postgres / Redis、Celeritas の接続)。鍵はその場で作る使い捨て。

#include <atomic>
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

using namespace cr;
using namespace cr::test;
using namespace std::chrono_literals;
using Operation = portus::ServiceLinkOperation;
using Fields = portus::Json;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

namespace {

constexpr std::uint16_t hello = 0x7f01; // 試験だけの操作
const std::string secret = "a-secret-for-tests-only";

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

std::string encoded(const Fields& params) { return portus::cbor_encode(params).bytes.value(); }

std::string local_name(const std::string& service) {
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
	[[nodiscard]] Running open(wire::LinkTimes times = {.look = 20ms, .hold = 300ms, .silence = 2000ms, .stale = 500ms}) {
		link.reset();
		link = std::make_unique<wire::ServiceLink>(*db, *world().sessions, world().config, times, local_name("cernere"));
		return {};
	}
};
Stage& stage() {
	static Stage s;
	return s;
}
Stage::Running::~Running() { stage().link.reset(); }

Json command(const std::string& action, const Json& payload, const std::string& resource = {}, const std::string& actor = admin) {
	return world().command(actor, "service_link", action, payload, resource);
}
std::string register_key(const std::string& project, const KeyPair& key) {
	return command("register_key", Json{{"projectKey", project}, {"publicKeyPem", key.public_pem}}, project).at("id").get<std::string>();
}
void allow(const std::string& from, const std::string& to, bool allowed = true) {
	command("allow", Json{{"from", from}, {"to", to}, {"allowed", allowed}}, from + ":" + to);
}

/** 毎回同じ登録から始める: alpha → beta だけを認め、gamma はだれともつながない。 */
void reset() {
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
	Service(std::string name, const KeyPair& key, bool remote = false)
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
			address.url = "wss://127.0.0.1:" + std::to_string(stage().link->remote_port());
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

bool wait_until(const std::function<bool()>& done, std::chrono::milliseconds limit = 10s) {
	const auto end = std::chrono::steady_clock::now() + limit;
	while (!done()) {
		if (std::chrono::steady_clock::now() > end) return false;
		std::this_thread::sleep_for(5ms);
	}
	return true;
}

} // namespace

World& cr::test::world() {
	static World w([](World& self) {
		const auto seed = lapilli::crypto::random_bytes(32);
		const auto key = core::paseto::ed25519_public_from_seed(seed);
		self.config.paseto = core::paseto::Keyset{"v1", seed, key, {{"v1", key, true}}};
		self.config.service_link = app::ServiceLinkConfig{.private_key_pem = stage().own.private_pem, .port = 0};
		self.config.listen_hosts = {"127.0.0.1"};
		app::service_keys::register_commands(*self.dispatcher);
	});
	return w;
}

LAPILLI_TEST("鍵を登録できるのは管理者だけで、1 つのサービスに 2 つまで。秘密鍵は受けない") {
	reset();
	const KeyPair second, third;
	const auto refused = [](const std::string& action, const Json& payload, const std::string& resource, const std::string& actor = admin) {
		return refusal([&] { command(action, payload, resource, actor); });
	};
	const Json good{{"projectKey", "alpha"}, {"publicKeyPem", second.public_pem}};
	LAPILLI_CHECK_EQ(refused("register_key", good, "alpha", alice), "403 System admin required");
	LAPILLI_CHECK(refused("register_key", good, "").starts_with("403"));
	LAPILLI_CHECK(refused("register_key", good, "beta").starts_with("403"));
	LAPILLI_CHECK_EQ(refused("register_key", Json{{"projectKey", "alpha"}, {"publicKeyPem", second.private_pem}}, "alpha"), "400 An Ed25519 public key (PEM) is required");
	LAPILLI_CHECK_EQ(refused("register_key", Json{{"projectKey", "alpha"}, {"publicKeyPem", world().key.private_pem()}}, "alpha"), "400 An Ed25519 public key (PEM) is required");
	LAPILLI_CHECK_EQ(refused("register_key", Json{{"projectKey", "nobody"}, {"publicKeyPem", second.public_pem}}, "nobody"), "404 Project not found");
	auto extra = good;
	extra["expiresAt"] = "2099-01-01T00:00:00Z";
	LAPILLI_CHECK_EQ(refused("register_key", extra, "alpha"), "400 Unknown field");

	const auto id = register_key("alpha", second);
	LAPILLI_CHECK_EQ(refused("register_key", good, "alpha"), "409 The key is already registered");
	LAPILLI_CHECK_EQ(refused("register_key", Json{{"projectKey", "beta"}, {"publicKeyPem", second.public_pem}}, "beta"), "409 The key is already registered");
	LAPILLI_CHECK_EQ(refused("register_key", Json{{"projectKey", "alpha"}, {"publicKeyPem", third.public_pem}}, "alpha"), "409 Revoke an old key first");
	LAPILLI_CHECK_EQ(refused("revoke_key", Json{{"id", app::random_uuid()}}, ""), "403 Action authentication required");
	command("revoke_key", Json{{"id", id}}, id);
	command("revoke_key", Json{{"id", id}}, id);
	register_key("alpha", third);
	LAPILLI_CHECK_EQ(refused("register_key", good, "alpha"), "409 The key is already registered");

	// 期限の切れた鍵は数に入らない。
	const KeyPair fourth;
	world().db.query("UPDATE service_transport_keys SET expires_at = now() WHERE fingerprint = $1", {third.fingerprint});
	register_key("alpha", fourth);

	int usable = 0;
	const auto listed = command("list", Json::object());
	for (const auto& key : listed.at("keys")) usable += key.at("projectKey") == "alpha" && key.at("usable") == true ? 1 : 0;
	LAPILLI_CHECK_EQ(usable, 2);
	LAPILLI_CHECK_EQ(refused("list", Json::object(), "", alice), "403 System admin required");
}

LAPILLI_TEST("呼んでよい向きは 1 つずつ決め、前からある双方向の組は 2 つに分けてから変える") {
	reset();
	const auto pairs = [] {
		std::string out;
		const auto listed = command("list", Json::object());
		for (const auto& pair : listed.at("pairs")) {
			out += pair.at("from").get<std::string>() + (pair.at("bidirectional") == true ? "<>" : ">") + pair.at("to").get<std::string>() + " ";
		}
		return out;
	};
	LAPILLI_CHECK_EQ(pairs(), "alpha>beta ");
	world().db.query("INSERT INTO relay_pairs (from_project_key, to_project_key) VALUES ('beta', 'gamma')", {});
	LAPILLI_CHECK_EQ(pairs(), "alpha>beta beta<>gamma ");
	allow("gamma", "beta", false);
	LAPILLI_CHECK_EQ(pairs(), "alpha>beta beta>gamma ");
	allow("beta", "gamma", false);
	allow("alpha", "beta", false);
	LAPILLI_CHECK_EQ(pairs(), "");
	LAPILLI_CHECK_EQ(refusal([] { allow("alpha", "alpha"); }), "400 from and to must differ");
	LAPILLI_CHECK_EQ(refusal([] { allow("alpha", "nobody"); }), "404 Project not found");
}

LAPILLI_TEST("一覧で相手を見つけ、認めた向きだけで呼べる。向きの変更は、張ってある接続のまま効く") {
	reset();
	const auto running = stage().open();
	LAPILLI_CHECK_EQ(stage().link->key_sha256(), stage().own.fingerprint);
	for (const bool remote : {false, true}) {
		Service alpha("alpha", stage().keys.at("alpha"), remote), beta("beta", stage().keys.at("beta"), remote);
		alpha.start_session();
		beta.start_session();
		LAPILLI_CHECK(wait_until([&] { return alpha.session->open() && beta.session->open(); }));
		LAPILLI_CHECK(alpha.node->peer({.service = "cernere"}).route() == (remote ? celeritas::Route::Remote : celeritas::Route::Local));
		LAPILLI_CHECK_EQ(alpha.greet("beta"), "alpha");
		LAPILLI_CHECK_EQ(beta.greet("alpha"), "no credential");
		LAPILLI_CHECK_EQ(alpha.greet("gamma"), "no credential");
		LAPILLI_CHECK(beta.trust.has_scope("alpha", "schedule:read"));

		// 逆向きも認めると、張ってある接続のまま呼べるようになり、取り消すとすぐ断られる。
		allow("beta", "alpha");
		LAPILLI_CHECK(wait_until([&] { return alpha.trust.service_for_key(stage().keys.at("beta").fingerprint) && beta.greet("alpha") == "beta"; }));
		const auto held = beta.session->token_for("alpha").value_or("");
		allow("beta", "alpha", false);
		LAPILLI_CHECK(wait_until([&] { return beta.greet_with("alpha", held) == "refused"; }));
		LAPILLI_CHECK_EQ(alpha.greet("beta"), "alpha");
		LAPILLI_CHECK_EQ(alpha.cuts.load() + beta.cuts.load(), 0);
	}
}

LAPILLI_TEST("失効した鍵は接続ごと切れ、新しい鍵が引き継ぐ") {
	reset();
	const auto running = stage().open();
	const KeyPair next;
	register_key("alpha", next);
	Service beta("beta", stage().keys.at("beta"));
	beta.start_session();
	{
		Service alpha("alpha", stage().keys.at("alpha"));
		alpha.start_session();
		LAPILLI_CHECK(wait_until([&] { return alpha.session->open() && beta.session->open() && alpha.greet("beta") == "alpha"; }));
		const auto held = alpha.session->token_for("beta").value_or("");
		const auto listed = command("list", Json::object()).at("keys");
		std::string old_key;
		for (const auto& key : listed) {
			if (key.at("fingerprint") == stage().keys.at("alpha").fingerprint) old_key = key.at("id").get<std::string>();
		}
		command("revoke_key", Json{{"id", old_key}}, old_key);
		LAPILLI_CHECK(wait_until([&] { return alpha.cuts > 0 && alpha.greet_with("beta", held) != "alpha"; }));
		LAPILLI_CHECK_EQ(alpha.greet_with("beta", held), "lost"); // 接続そのものを断る
		LAPILLI_CHECK(!alpha.session->open());
	}
	Service alpha("alpha", next);
	alpha.start_session();
	LAPILLI_CHECK(wait_until([&] { return alpha.session->open() && alpha.greet("beta") == "alpha"; }));
	LAPILLI_CHECK_EQ(beta.cuts.load(), 0);
}

LAPILLI_TEST("client secret を替えるとセッションが終わり、前に出した資格も通らなくなる") {
	reset();
	const auto running = stage().open();
	Service alpha("alpha", stage().keys.at("alpha")), beta("beta", stage().keys.at("beta"));
	alpha.start_session();
	beta.start_session();
	LAPILLI_CHECK(wait_until([&] { return alpha.session->open() && beta.session->open() && alpha.greet("beta") == "alpha"; }));
	const auto held = alpha.session->token_for("beta").value_or("");
	world().db.query("UPDATE managed_projects SET client_secret_hash = $1, credential_generation = credential_generation + 1 WHERE key = 'alpha'",
	                 {core::bcrypt::hash("another-secret-for-tests", 4)});
	LAPILLI_CHECK(wait_until([&] { return alpha.greet_with("beta", held) == "refused"; }));
	LAPILLI_CHECK(wait_until([&] { return alpha.cuts > 0 && !alpha.session->open(); }));
	world().db.query("UPDATE managed_projects SET client_secret_hash = $1 WHERE key = 'alpha'", {core::bcrypt::hash(secret, 4)});
	world().redis.command({"FLUSHDB"}); // 間違えた回数
	LAPILLI_CHECK(wait_until([&] { return alpha.session->open(); }));
	LAPILLI_CHECK(wait_until([&] { return alpha.greet("beta") == "alpha"; }));
	// 登録を止めると、接続も切れる。
	world().db.query("UPDATE managed_projects SET is_active = false WHERE key = 'alpha'", {});
	LAPILLI_CHECK(wait_until([&] { return alpha.greet("beta") != "alpha" && !alpha.session->open(); }));
}

LAPILLI_TEST("操作ごとに、断るべきものを決めた番号で断る") {
	reset();
	const auto running = stage().open();
	Service alpha("alpha", stage().keys.at("alpha"));
	const auto key = stage().keys.at("alpha").fingerprint;
	LAPILLI_CHECK_EQ(alpha.link(Operation::open_session, "client-alpha:" + secret, Fields::object({{"key", key}}), 2), "1");
	LAPILLI_CHECK_EQ(alpha.link(Operation::open_session, "client-alpha:wrong", Fields::object({{"key", key}})), "2");
	LAPILLI_CHECK_EQ(alpha.link(Operation::open_session, "client-alpha", Fields::object({{"key", key}})), "2");
	LAPILLI_CHECK_EQ(alpha.link(Operation::open_session, "client-beta:" + secret, Fields::object({{"key", key}})), "2"); // ほかのサービスの資格
	LAPILLI_CHECK_EQ(alpha.link(Operation::open_session, "client-alpha:" + secret, Fields::object()), "3");
	LAPILLI_CHECK_EQ(alpha.link(Operation::open_session, "client-alpha:" + secret, Fields::object({{"key", key}, {"more", 1}})), "3");
	LAPILLI_CHECK_EQ(alpha.link(Operation::open_session, "client-alpha:" + secret, Fields::object({{"key", stage().keys.at("beta").fingerprint}})), "4");
	LAPILLI_CHECK_EQ(alpha.open_session(), "ok");
	const auto session = alpha.last.at("session").as_string(), own = alpha.last.at("token").as_string(),
	           revision = alpha.last.at("register").at("revision").as_string();
	LAPILLI_CHECK_EQ(alpha.last.at("expiresInMs").as_number(), 900000.0);

	const auto issue = [&](const std::string& auth, const std::string& id, const std::string& audience) {
		return alpha.link(Operation::issue_service_auth, auth, Fields::object({{"session", id}, {"audience", audience}}));
	};
	LAPILLI_CHECK_EQ(issue("", session, "beta"), "2");
	LAPILLI_CHECK_EQ(issue("client-alpha:" + secret, session, "beta"), "2"); // 開くとき以外は使えない
	LAPILLI_CHECK_EQ(issue(own, session, "gamma"), "4");
	LAPILLI_CHECK_EQ(issue(own, session, "nobody"), "4");
	LAPILLI_CHECK_EQ(issue(own, "another", "beta"), "5");
	LAPILLI_CHECK_EQ(issue(own, session, "beta"), "ok");
	const auto for_beta = alpha.last.at("token").as_string();
	LAPILLI_CHECK_EQ(issue(for_beta, session, "beta"), "2"); // 宛先が違う
	LAPILLI_CHECK_EQ(issue(own, session, "cernere"), "ok");
	LAPILLI_CHECK_EQ(alpha.link(Operation::wait_register, own, Fields::object({{"session", "another"}, {"revision", revision}})), "5");
	LAPILLI_CHECK_EQ(alpha.link(Operation::wait_register, own, Fields::object({{"session", session}})), "3");

	// 変化が無ければ空、違う版を渡せば今の一覧。
	LAPILLI_CHECK_EQ(alpha.link(Operation::wait_register, own, Fields::object({{"session", session}, {"revision", revision}})), "ok");
	LAPILLI_CHECK(alpha.last.members().empty());
	LAPILLI_CHECK_EQ(alpha.link(Operation::wait_register, own, Fields::object({{"session", session}, {"revision", ""}})), "ok");
	LAPILLI_CHECK_EQ(alpha.last.at("register").at("revision").as_string(), revision);
	LAPILLI_CHECK_EQ(alpha.last.at("register").at("peers").items().size(), std::size_t{1});

	// もう一度開くと、前のセッションは終わる。
	LAPILLI_CHECK_EQ(alpha.open_session(), "ok");
	LAPILLI_CHECK_EQ(issue(own, session, "beta"), "5");

	// 登録していない鍵では、つながらない。
	const KeyPair stranger;
	Service nobody("stranger", stranger);
	LAPILLI_CHECK_EQ(nobody.open_session(), "lost");
}

LAPILLI_TEST("間違えた資格の回数は、サービスごとに数える") {
	reset();
	const auto running = stage().open();
	Service alpha("alpha", stage().keys.at("alpha")), beta("beta", stage().keys.at("beta"));
	for (int i = 0; i < 10; ++i) LAPILLI_CHECK_EQ(alpha.link(Operation::open_session, "client-alpha:wrong", Fields::object({{"key", stage().keys.at("alpha").fingerprint}})), "2");
	LAPILLI_CHECK_EQ(alpha.open_session(), "2");
	LAPILLI_CHECK_EQ(beta.open_session(), "ok");
}

LAPILLI_TEST("次を待たないサービスのセッションは終わり、台帳を読めない間は古い一覧で答えない") {
	reset();
	const auto running = stage().open({.look = 20ms, .hold = 100ms, .silence = 200ms, .stale = 300ms});
	Service alpha("alpha", stage().keys.at("alpha"));
	Fields opened;
	const auto open = [&] {
		const bool ok = alpha.open_session() == "ok";
		if (ok) opened = alpha.last;
		return ok;
	};
	const auto wait = [&] {
		return alpha.link(Operation::wait_register, opened.at("token").as_string(),
		                  Fields::object({{"session", opened.at("session")}, {"revision", opened.at("register").at("revision")}}));
	};
	LAPILLI_CHECK(open());
	LAPILLI_CHECK_EQ(wait(), "ok");
	std::this_thread::sleep_for(400ms); // 次を待たないまま時間が過ぎた
	LAPILLI_CHECK_EQ(wait(), "5");
	// DB を読めない間は、待っている要求にも新しい要求にも、時間を置いて頼み直すように答える。
	const auto again = stage().open({.look = 20ms, .hold = 5000ms, .silence = 10000ms, .stale = 300ms});
	LAPILLI_CHECK(wait_until(open));
	stage().db->broken = true;
	LAPILLI_CHECK_EQ(wait(), "7 retryable");
	LAPILLI_CHECK_EQ(wait(), "7 retryable");
	stage().db->broken = false;
	LAPILLI_CHECK(wait_until([&] {
		return alpha.link(Operation::issue_service_auth, opened.at("token").as_string(), Fields::object({{"session", opened.at("session")}, {"audience", "beta"}})) == "ok";
	}));
}

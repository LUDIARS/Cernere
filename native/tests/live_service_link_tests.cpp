// Domain: service-link
// サービス間の接続の受け口を端から端まで (実際の Postgres / Redis、Celeritas の接続)。鍵はその場で作る使い捨て。

#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "app/operator_tools.hpp"
#include "lapilli/fs.hpp"
#include "live_link_world.hpp"

using namespace cr;
using namespace cr::test;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

World& cr::test::world() {
	static World w(prepare_link);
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

LAPILLI_TEST("サーバの上の cernere-admin でも登録・失効・組の変更ができ、動いている受け口にそのまま効く") {
	reset();
	const auto folder = std::filesystem::temp_directory_path() / ("crl-" + app::random_uuid());
	std::filesystem::create_directory(folder);
	const auto run = [](const std::vector<std::string>& arguments) {
		const auto env = [](const std::string& name) { return name == "DATABASE_URL" ? std::optional(test::env_or_empty("CR_TEST_DATABASE_URL")) : std::nullopt; };
		try {
			return app::operators::run(arguments, env, world().network.outbound()).message;
		} catch (const std::exception& error) {
			return "failed: " + app::operators::failure_message(error);
		}
	};
	const auto add = [&](const std::string& project, const std::string& text) {
		const auto file = folder / "key.pub";
		std::ofstream(file, std::ios::binary) << text;
		return run({"register-service-key", "--project", project, "--public-key-file", lapilli::fs::to_utf8(file)});
	};
	const KeyPair next;
	const auto running = stage().open();
	Service beta("beta", stage().keys.at("beta")), alpha("alpha", next);
	beta.start_session();
	alpha.start_session();

	LAPILLI_CHECK_EQ(add("alpha", next.private_pem), "failed: An Ed25519 public key (PEM) is required");
	LAPILLI_CHECK_EQ(add("alpha", next.public_pem + std::string(5000, ' ')), "failed: An Ed25519 public key (PEM) is required");
	LAPILLI_CHECK_EQ(add("nobody", next.public_pem), "failed: Project not found");
	LAPILLI_CHECK_EQ(run({"register-service-key", "--project", "alpha", "--public-key-file", lapilli::fs::to_utf8(folder / "none")}), "failed: The public key file cannot be read");
	const auto made = add("alpha", next.public_pem);
	LAPILLI_CHECK(made.starts_with("service key registered: alpha (id: ") && made.contains("; fingerprint: " + next.fingerprint + "; expires: 2"));
	const auto id = made.substr(made.find("id: ") + 4, 36);
	const auto row = world().db.query("SELECT created_by FROM service_transport_keys WHERE id = $1", {id});
	LAPILLI_CHECK(row.size() == 1 && !row.rows[0][0]);
	LAPILLI_CHECK(wait_until([&] { return alpha.session->open() && beta.session->open() && alpha.greet("beta") == "alpha"; }));

	LAPILLI_CHECK_EQ(run({"allow-service-link", "--from", "beta", "--to", "alpha", "--allowed", "true"}), "service link allowed: beta -> alpha");
	LAPILLI_CHECK(wait_until([&] { return beta.greet("alpha") == "beta"; }));
	LAPILLI_CHECK_EQ(run({"allow-service-link", "--from", "beta", "--to", "alpha", "--allowed", "false"}), "service link refused: beta -> alpha");
	LAPILLI_CHECK(run({"allow-service-link", "--from", "beta", "--to", "alpha", "--allowed", "yes"}).starts_with("failed: usage:"));
	LAPILLI_CHECK_EQ(run({"allow-service-link", "--from", "beta", "--to", "nobody", "--allowed", "true"}), "failed: Project not found");

	for (int i = 0; i < 2; ++i) LAPILLI_CHECK_EQ(run({"revoke-service-key", "--id", id}), "service key revoked: alpha (id: " + id + ")");
	LAPILLI_CHECK(wait_until([&] { return alpha.cuts > 0 && !alpha.session->open(); }));
	LAPILLI_CHECK_EQ(run({"revoke-service-key", "--id", app::random_uuid()}), "failed: Key not found");
	LAPILLI_CHECK_EQ(run({"revoke-service-key", "--id", "alpha"}), "failed: Key not found");

	world().db.query("UPDATE service_transport_keys SET expires_at = now() WHERE project_key = 'gamma'", {});
	const auto listed = run({"list-service-links"});
	LAPILLI_CHECK(listed.starts_with("keys:\n  usable   alpha  id: ") && listed.contains("\n  revoked  alpha  id: " + id + "  fingerprint: " + next.fingerprint + "  expires: "));
	LAPILLI_CHECK(listed.contains("\n  expired  gamma  id: ") && listed.ends_with("\npairs:\n  alpha -> beta"));
	std::filesystem::remove_all(folder);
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

LAPILLI_TEST("変化を待つ要求が残っていても、待たせずに止まり、開き直すとサービスは自分でつなぎ直す") {
	reset();
	for (const bool remote : {false, true}) {
		const auto running = stage().open({.look = 20ms, .hold = 10s, .silence = 15s, .stale = 5s});
		Service alpha("alpha", stage().keys.at("alpha"), remote);
		alpha.start_session();
		LAPILLI_CHECK(wait_until([&] { return alpha.session->open(); }));
		std::this_thread::sleep_for(100ms); // 次の変化を待ち始めている
		const auto before = std::chrono::steady_clock::now();
		stage().link.reset();
		LAPILLI_CHECK(std::chrono::steady_clock::now() - before < 700ms); // Celeritas が待つ上限 (1 秒) に掛からない
		LAPILLI_CHECK(wait_until([&] { return !alpha.session->open(); }));
		if (remote) continue; // port は毎回変わる
		const auto again = stage().open();
		LAPILLI_CHECK(wait_until([&] { return alpha.session->open(); }));
	}
}

LAPILLI_TEST("別の PC から受けるアドレスを選べ、ほかのアドレスでは受けない") {
	reset();
	auto& chosen = world().config.service_link->host;
	chosen = "127.0.0.2";
	{
		const auto running = stage().open();
		Service here("alpha", stage().keys.at("alpha"), true, "127.0.0.2"), elsewhere("beta", stage().keys.at("beta"), true);
		LAPILLI_CHECK_EQ(here.open_session(), "ok");
		LAPILLI_CHECK_EQ(elsewhere.open_session(), "lost");
	}
	chosen.clear();
	const auto running = stage().open();
	Service beta("beta", stage().keys.at("beta"), true);
	LAPILLI_CHECK_EQ(beta.open_session(), "ok"); // 選ばなければ、一般の待受の先頭
}

LAPILLI_TEST("起動の前の点検は、動いている受け口の隣で試せて、開けない理由を知らせる") {
	reset();
	auto config = world().config;
	const auto tried = [&config] {
		try {
			return wire::try_service_link(config);
		} catch (const std::exception& error) {
			return std::string(error.what());
		}
	};
	const std::filesystem::path folder = std::filesystem::temp_directory_path() / ("crl-" + app::random_uuid().substr(0, 8)); // 口の path には長さの上限がある
	::setenv("XDG_RUNTIME_DIR", folder.c_str(), 1); // まだ無いフォルダ
	LAPILLI_CHECK(tried().starts_with("cannot listen for services: the folder for services on this machine"));
	std::filesystem::create_directory(folder);
	{
		const auto running = stage().open();
		for (int i = 0; i < 2; ++i) LAPILLI_CHECK_EQ(tried(), "this machine and 127.0.0.1 (port 0 is not tried)");
		Service alpha("alpha", stage().keys.at("alpha"));
		LAPILLI_CHECK_EQ(alpha.open_session(), "ok"); // 点検は、動いている受け口に触れない
	}
	config.service_link->host = "10.255.255.254"; // この PC に無いアドレス
	LAPILLI_CHECK(tried().contains("cannot use 10.255.255.254 (CERNERE_SERVICE_LINK_HOST"));
	config.service_link->port.reset();
	LAPILLI_CHECK_EQ(tried(), "this machine");
	config.service_link->private_key_pem = "not a key";
	LAPILLI_CHECK(!tried().starts_with("this machine"));
	::unsetenv("XDG_RUNTIME_DIR");
	std::filesystem::remove_all(folder);
}

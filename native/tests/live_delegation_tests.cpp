// Domain: native-live-verification
#include <barrier>
#include <future>

#include "delegation_lab.hpp"

namespace cr::test {
using namespace lab;
static const RequireEnv required{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

World& world() {
	static World w(prepare);
	return w;
}

template<class F> int status(F call) {
	try {
		call();
		return 200;
	} catch (const app::AppError& err) {
		return err.status();
	}
}

LAPILLI_TEST("WebAuthn consent, actual Ct peers, durable one-use operations and reconnect") {
	auto& w = world();
	auto& a = *authority;
	register_key(project, stage().keys.at("sender"));
	register_key("beta", stage().keys.at("beta"));
	allow(project, "beta");
	auto running = stage().open({.look=100ms, .hold=300ms, .silence=90000ms, .stale=2000ms}, &a);
	Service sender("sender", stage().keys.at("sender"), true);
	Service receiver("beta", stage().keys.at("beta"), true);
	LAPILLI_CHECK(sender.open_session() == "ok" && receiver.open_session() == "ok");
	Gateway gateway;
	auto client = std::make_unique<Client>(gateway, "sender", sender.last.at("token").as_string());
	Client backend(gateway, "beta", receiver.last.at("token").as_string());
	auto from = client->join();
	auto to = backend.join();
	Browser browser;
	LAPILLI_CHECK(browser.send("preview", {{"connectionId", from.id()}, {"scope", "operator:identity"}}).contains("code"));
	LAPILLI_CHECK(browser.send("preview", {{"connectionId", from.id()}, {"scope", "production:stop"}}).contains("code"));
	LAPILLI_CHECK(browser.send("preview", {{"connectionId", to.id()}, {"scope", "nexus:read"}}).contains("code"));
	const auto id = browser.consent(from);
	const Json ref{{"grantId", id}};
	LAPILLI_CHECK(client->call(id) && !backend.call(id));
	const auto terms = browser.send("inspect", ref).at("payload");
	LAPILLI_CHECK(terms.at("sub") == admin && terms.at("iss") == frontend && !terms.contains("sessionDigest"));
	const Json credentials{{"clientId","client-sender"},{"clientSecret",secret}};
	OperatorSocket owner(credentials), parallel(credentials);
	const auto verifier = base64url_encode(random_bytes(32));
	auto login = [&] {
		return owner.ask("login", {{"code",browser.login_code(verifier)}, {"codeVerifier",verifier}}).at("operatorToken");
	};
	auto token = login();
	owner.reject_duplicate();
	const Json v = "cc.business.v2";
	Json intent{{"requestId","request-1"}, {"scope","nexus:delegate"}, {"operation",103}, {"version",1},
	            {"task","task"}, {"run","run"}, {"attempt","attempt-1"}, {"resource","sample"}, {"limitMicros",30}};
	Json binding{{"generation",1},{"senderId","sender-a"},{"connectionId",from.id()}};
	auto request_grant = [&](const std::string& consent) {
		return Json{{"v",v},{"operatorToken",token},{"consentId",consent},{"revision",7},{"binding",binding},{"intent",intent}};
	};
	auto verify = [&](const Json& grant) {
		return Json{{"v",v},{"grantRef",grant.at("grantRef")},{"binding",binding},{"intent",intent}};
	};
	// Use the shipping service-link.command endpoint, with no in-process Peer handoff.
	const auto transport = [&](Service& endpoint, const std::string& action, const Json& body) {
		auto answer = endpoint.ask("cernere", 0x0504, endpoint.last.at("token").as_string(),
		    Fields::object({{"module","delegation"},{"action",action},{"payload",body.dump()}}));
		return answer.body ? Json::parse(answer.body->at("result").as_string()) : Json();
	};
	const Json hello_body{{"v", v}};
	LAPILLI_CHECK(transport(receiver, "channel", hello_body).is_null());
	LAPILLI_CHECK(transport(sender, "channel", {{"v", v}, {"connectionId", from.id()}}).is_null());
	const auto address = transport(sender, "channel", hello_body);
	LAPILLI_CHECK(address == transport(sender, "channel", hello_body) && address.at("connectionId") != from.id());
	const auto direct = browser.consent(address.at("connectionId").get<std::string>(), "nexus:delegate");
	const Json direct_ticket{{"v",v},{"consentId",direct}};
	LAPILLI_CHECK(transport(sender, "ticket", {{"v",v},{"consentId",id}}).is_null());
	LAPILLI_CHECK(transport(sender, "ticket", direct_ticket).contains("ticket"));
	const auto original = binding;
	binding = address;
	binding["generation"] = 1;
	intent["requestId"] = "runtime";
	const auto once = verify(owner.ask("grant",request_grant(direct)));
	LAPILLI_CHECK(owner.ask("grant_verify",once).contains("proof"));
	LAPILLI_CHECK(owner.ask("grant_verify",once).is_null());
	LAPILLI_CHECK(browser.send("revoke", {{"grantId",direct}}).at("payload").at("revoked") == true);
	LAPILLI_CHECK(transport(sender, "ticket", direct_ticket).is_null());
	binding = original;
	intent["requestId"] = "request-1";
	for (const auto* key : {"scope","operation","version","resource","limitMicros"}) {
		auto changed = request_grant(id);
		changed["intent"][key] = key == std::string("limitMicros") ? Json(101) : Json("other");
		LAPILLI_CHECK(owner.ask("grant", changed).is_null());
	}
	auto bad = request_grant(id);
	bad["binding"]["generation"] = 0;
	LAPILLI_CHECK(owner.ask("grant", bad).is_null());
	bad = request_grant(id);
	bad["binding"]["senderId"] = "other";
	LAPILLI_CHECK(owner.ask("grant", bad).is_null());
	bad = request_grant(id);
	bad["binding"]["connectionId"] = to.id();
	LAPILLI_CHECK(owner.ask("grant", bad).is_null());
	bad = request_grant(id);
	bad["extra"] = true;
	LAPILLI_CHECK(owner.ask("grant", bad).is_null());
	bad = request_grant(id);
	bad["intent"]["operation"] = 999;
	LAPILLI_CHECK(owner.ask("grant", bad).is_null());
	bad = request_grant(id);
	bad["intent"]["attempt"] = 0.5;
	LAPILLI_CHECK(owner.ask("grant", bad).is_null() && owner.failure == "invalid_request");
	bad["intent"]["attempt"] = 9007199254740992LL;
	LAPILLI_CHECK(owner.ask("grant", bad).is_null() && owner.failure == "invalid_request");
	auto grant = owner.ask("grant",request_grant(id));
	LAPILLI_CHECK(grant.is_object() && grant.at("expiresAt") <= core::now_ms()/1000+30);
	LAPILLI_CHECK(owner.ask("grant",request_grant(id)) == grant);
	auto changed = request_grant(id);
	changed["intent"]["limitMicros"] = 20;
	LAPILLI_CHECK(owner.ask("grant",changed).is_null());
	auto exchange = verify(grant);
	changed = exchange;
	changed["intent"]["task"] = "different";
	LAPILLI_CHECK(owner.ask("grant_verify",changed).is_null());
	std::barrier race(2);
	auto consume = [&](OperatorSocket& socket) {
		race.arrive_and_wait();
		return socket.ask("grant_verify",exchange);
	};
	auto f = std::async(std::launch::async, [&] { return consume(parallel); });
	const auto first = consume(owner), second = f.get();
	LAPILLI_CHECK(first.is_null() != second.is_null());
	const auto proof = (first.is_null() ? second : first).at("proof").get<std::string>();
	auto info = core::paseto::verify(*w.config.paseto,proof,"beta",core::now_ms());
	LAPILLI_CHECK(info.at("typ") == v && info.at("aud") == "beta" && info.at("sub") == admin && info.at("iss") == frontend);
	LAPILLI_CHECK(info.at("consent").at("route").at("model") == "model" && info.at("consent").at("tenantId") == tenant);
	LAPILLI_CHECK(info.at("consent").at("tenantKind") == (personal ? "personal" : "organization"));
	LAPILLI_CHECK(info.at("consent").at("membershipRole") == (personal ? Json(nullptr) : Json("owner")));
	LAPILLI_CHECK(info.at("binding") == binding && info.at("intent") == intent);
	LAPILLI_CHECK(info.at("consent").at("actor") == "actor" && info.at("consent").at("service") == "sender");
	LAPILLI_CHECK(owner.ask("grant_verify",exchange).is_null());
	LAPILLI_CHECK(owner.ask("grant",request_grant(id)) == grant);
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM cr_operation_proof WHERE consumed_at IS NOT NULL AND request_id<>'runtime'").size() == 1);
	Authority restarted(w.db, *w.sessions, w.config, policy());
	LAPILLI_CHECK(status([&] { restarted.caller(from,id); }) == 401);

	intent["requestId"] = app::random_uuid();
	if (!personal) {
		const auto timed = owner.ask("grant",request_grant(id));
		const auto deadline = timed.at("expiresAt").get<std::int64_t>();
		while (core::now_ms()/1000 <= deadline) {
			std::this_thread::sleep_for(2s);
			LAPILLI_CHECK(client->join().id() == from.id());
		}
		LAPILLI_CHECK(owner.ask("grant_verify",verify(timed)).is_null() && owner.failure == "unauthenticated");
		LAPILLI_CHECK(owner.ask("grant",request_grant(id)).is_null());
		LAPILLI_CHECK(client->call(id));
		intent["requestId"] = app::random_uuid();
	}
	auto old = verify(owner.ask("grant",request_grant(id)));
	w.db.exec_script("ALTER TABLE cr_operation_proof RENAME TO unavailable_proofs");
	LAPILLI_CHECK(owner.ask("grant_verify",old).is_null() && owner.failure == "unavailable");
	w.db.exec_script("ALTER TABLE unavailable_proofs RENAME TO cr_operation_proof");
	auto superseded = a.ticket(from, id);
	auto ticket = a.ticket(from, id);
	Client replacement(gateway, "sender", sender.last.at("token").as_string());
	auto fresh = replacement.join();
	LAPILLI_CHECK(fresh.id() != from.id() && !replacement.call(id));
	LAPILLI_CHECK(status([&] { a.prepare_resume(fresh, id, ticket); }) == 403);
	auto decision = a.caller(from, id);
	client.reset();
	LAPILLI_CHECK(wait_until([&] { return !from.live(); }));
	LAPILLI_CHECK(!decision.authorize(celeritas::SubjectUse::WriteResponse));
	LAPILLI_CHECK(owner.ask("grant_verify",old).is_null());
	LAPILLI_CHECK(status([&] { a.prepare_resume(fresh, id, superseded); }) == 401);
	LAPILLI_CHECK(status([&] { a.prepare_resume(to, id, ticket); }) == 403);
	binding["generation"] = 2;
	binding["connectionId"] = fresh.id();
	const Json rebind{{"v",v},{"operatorToken",token},{"consentId",id},{"revision",7},{"binding",binding},{"previousGeneration",1}};
	LAPILLI_CHECK(owner.ask("grant_rebind",rebind).is_null());
	a.prepare_resume(fresh,id,ticket);
	LAPILLI_CHECK(owner.ask("grant_rebind",rebind).at("generation") == 2);
	LAPILLI_CHECK(owner.ask("grant_rebind",rebind).is_null());
	LAPILLI_CHECK(status([&] { a.prepare_resume(fresh,id,ticket); }) != 200);
	LAPILLI_CHECK(a.ticket(fresh,id) != ticket && replacement.call(id));
	LAPILLI_CHECK(owner.ask("grant_verify",old).is_null());
	const auto resumed = browser.send("inspect", ref).at("payload");
	LAPILLI_CHECK(resumed.at("exp") == terms.at("exp") && resumed.at("epoch") == 2);
	intent["requestId"] = app::random_uuid();
	auto outstanding = verify(owner.ask("grant",request_grant(id)));
	auto hook = a.caller(fresh, id);
	const Json revoke{{"v",v},{"operatorToken",token},{"consentId",id},{"revision",7}};
	LAPILLI_CHECK(owner.ask("grant_revoke",revoke).at("revoked") == true);
	LAPILLI_CHECK(!hook.authorize(celeritas::SubjectUse::WritePush) && !replacement.call(id));
	LAPILLI_CHECK(owner.ask("grant_verify",outstanding).is_null());
	LAPILLI_CHECK(status([&] { a.ticket(fresh,id); }) == 401);

	binding["generation"] = 1;
	const auto read = browser.consent(fresh,"nexus:read");
	intent["requestId"] = app::random_uuid();
	LAPILLI_CHECK(owner.ask("grant",request_grant(read)).is_null());
	intent["scope"] = "nexus:read";
	intent["operation"] = 102;
	LAPILLI_CHECK(owner.ask("grant",request_grant(read)).is_null());
	intent["task"] = intent["run"] = intent["attempt"] = nullptr;
	LAPILLI_CHECK(owner.ask("grant",request_grant(read)).is_null());
	intent["limitMicros"] = 0;
	LAPILLI_CHECK(owner.ask("grant_verify",verify(owner.ask("grant",request_grant(read)))).contains("proof"));
	intent["requestId"] = app::random_uuid();
	if (!personal) {
		w.db.query("UPDATE organization_members SET role='member' WHERE user_id=$1", {admin});
		LAPILLI_CHECK(owner.ask("grant",request_grant(read)).is_null());
		w.db.query("UPDATE organization_members SET role='owner' WHERE user_id=$1", {admin});
		token = login();
		LAPILLI_CHECK(owner.ask("grant",request_grant(read)).is_null() && !replacement.call(read));
	}
	const auto corrupt = browser.consent(fresh,"nexus:read");
	w.db.query("UPDATE cr_delegation SET consent='invalid' WHERE id=$1", {corrupt});
	LAPILLI_CHECK(owner.ask("grant",request_grant(corrupt)).is_null());
	const auto end = browser.consent(fresh,"nexus:read");
	outstanding = verify(owner.ask("grant",request_grant(end)));
	LAPILLI_CHECK(owner.ask("logout", {{"operatorToken",token}}).at("revoked") == true);
	LAPILLI_CHECK(owner.ask("grant_verify",outstanding).is_null());
	LAPILLI_CHECK(browser.send("revoke", {{"grantId",end}}).at("payload").at("revoked") == true);
	token = login();
	intent["requestId"] = app::random_uuid();
	const auto stopping = browser.consent(fresh,"nexus:read");
	auto last = verify(owner.ask("grant",request_grant(stopping)));
	const auto active = a.caller(fresh,stopping);
	gateway.node->stop();
	LAPILLI_CHECK(wait_until([&] { return !fresh.live(); }));
	LAPILLI_CHECK(!active.authorize(celeritas::SubjectUse::Execute));
	LAPILLI_CHECK(owner.ask("grant_verify",last).is_null());
	LAPILLI_CHECK(w.db.query("SELECT 1 FROM cr_operation_proof WHERE consumed_at IS NOT NULL AND request_id<>'runtime'").size() == 2);
}
} // namespace cr::test

// Domain: session-lifecycle
// app/session_registry: relay の範囲 (同じ利用者・連携アカウントだけ) と送り主の除外。

#include <mutex>

#include "app/session_registry.hpp"
#include "app/session_store.hpp"
#include "lapilli/test/check.hpp"

using namespace cr::app;
using cr::core::ws::RelayTarget;

namespace {

struct FakeSink : SessionSink {
	std::vector<Json> got;
	std::vector<int> closed;
	void deliver(Json m) override { got.push_back(std::move(m)); }
	void close(int code, const std::string&) override { closed.push_back(code); }
};

struct Fixture {
	SessionRegistry reg;
	std::shared_ptr<FakeSink> a1 = std::make_shared<FakeSink>();
	std::shared_ptr<FakeSink> a2 = std::make_shared<FakeSink>();
	std::shared_ptr<FakeSink> b1 = std::make_shared<FakeSink>();
	std::shared_ptr<FakeSink> fed = std::make_shared<FakeSink>();
	Fixture() {
		reg.register_session("sa1", "userA", a1);
		reg.register_session("sa2", "userA", a2);
		reg.register_session("sb1", "userB", b1);
		reg.register_session("sf1", "userF", fed);
	}
};

RelayGroup solo(const std::string& user) { return {user, {user}}; }

} // namespace

LAPILLI_TEST("broadcast reaches own other sessions only") {
	Fixture f;
	LAPILLI_CHECK(f.reg.relay("sa1", "userA", RelayTarget{}, 1, solo("userA")));
	LAPILLI_CHECK(f.a1->got.empty());
	LAPILLI_CHECK_EQ(f.a2->got.size(), std::size_t{1});
	LAPILLI_CHECK(f.b1->got.empty());
	LAPILLI_CHECK_EQ(f.a2->got[0]["from_session"].get<std::string>(), std::string("sa1"));
}

LAPILLI_TEST("relay to another user or their session is refused and sends nothing") {
	Fixture f;
	LAPILLI_CHECK(!f.reg.relay("sa1", "userA", RelayTarget{RelayTarget::Kind::user, "userB"}, 1, solo("userA")));
	LAPILLI_CHECK(!f.reg.relay("sa1", "userA", RelayTarget{RelayTarget::Kind::session, "sb1"}, 1, solo("userA")));
	LAPILLI_CHECK(!f.reg.relay("sa1", "userA", RelayTarget{RelayTarget::Kind::session, "missing"}, 1, solo("userA")));
	LAPILLI_CHECK(f.b1->got.empty() && f.a2->got.empty());
}

LAPILLI_TEST("own session target and own user target") {
	Fixture f;
	LAPILLI_CHECK(f.reg.relay("sa1", "userA", RelayTarget{RelayTarget::Kind::session, "sa2"}, 1, solo("userA")));
	LAPILLI_CHECK(f.reg.relay("sa1", "userA", RelayTarget{RelayTarget::Kind::user, "userA"}, 2, solo("userA")));
	LAPILLI_CHECK_EQ(f.a2->got.size(), std::size_t{2});
}

LAPILLI_TEST("federated accounts count as the same person (subject or account id)") {
	Fixture f;
	const RelayGroup group{"subject-1", {"userA", "userF"}};
	LAPILLI_CHECK(f.reg.relay("sa1", "userA", RelayTarget{RelayTarget::Kind::user, "subject-1"}, 1, group));
	LAPILLI_CHECK_EQ(f.fed->got.size(), std::size_t{1});
	LAPILLI_CHECK(f.reg.relay("sa1", "userA", RelayTarget{RelayTarget::Kind::session, "sf1"}, 2, group));
	LAPILLI_CHECK_EQ(f.fed->got.size(), std::size_t{2});
	LAPILLI_CHECK(f.b1->got.empty());
}

LAPILLI_TEST("online tracking and close_user") {
	Fixture f;
	LAPILLI_CHECK(f.reg.is_online("userA"));
	f.reg.unregister("sa1");
	LAPILLI_CHECK(f.reg.is_online("userA"));
	f.reg.unregister("sa2");
	LAPILLI_CHECK(!f.reg.is_online("userA"));
	f.reg.unregister("sa2");
	f.reg.close_user("userB", "revoked");
	LAPILLI_CHECK_EQ(f.b1->closed.size(), std::size_t{1});
	LAPILLI_CHECK_EQ(f.b1->closed[0], 1008);
	LAPILLI_CHECK_EQ(f.reg.size(), std::size_t{2});
}

LAPILLI_TEST("記録に書く接続の印は、番号ごとに決まり、番号そのものを含まない") {
	const std::string id = "00000000-0000-4000-8000-000000000001";
	// server/tests/logging/session-label.test.ts と同じ値。
	LAPILLI_CHECK_EQ(session_log_label(id), std::string("11e594f48195"));
	LAPILLI_CHECK(session_log_label(id + "x") != session_log_label(id));
}

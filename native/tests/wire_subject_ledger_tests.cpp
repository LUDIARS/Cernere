// Domain: service-link
// 利用者の証明の控え: 見張り、失効の番号、受け取り、後始末。
#include "lapilli/test/check.hpp"
#include "wire/subject_ledger.hpp"

using namespace cr::wire;

namespace {

SubjectLogin login(const std::string& grant, const std::string& audience = "beta", const std::string& caller = "alpha") {
	SubjectLogin out;
	out.login.grant = grant;
	out.login.binding = "binding-" + grant;
	out.login.expires = 1000;
	out.caller = caller;
	out.audience = audience;
	out.id = subject_login_id(out.login, audience);
	return out;
}
std::string shown(const std::optional<Revocations>& news) {
	if (!news) return "refused";
	std::string out = std::to_string(news->seq) + ":";
	for (const auto& id : news->logins) {
		for (const std::string grant : {"one", "two", "three"}) out += id == subject_login_id(login(grant).login, "beta") ? " " + grant : "";
	}
	return out;
}

} // namespace

LAPILLI_TEST("login の番号は、同じログインと相手なら同じで、相手ごとに違い、元の番号を含まない") {
	const auto base = login("one");
	LAPILLI_CHECK_EQ(base.id, login("one").id);
	LAPILLI_CHECK(base.id != login("one", "gamma").id);
	LAPILLI_CHECK(base.id != login("two").id);
	LAPILLI_CHECK_EQ(base.id.size(), std::size_t{43});
	LAPILLI_CHECK(!base.id.contains("one"));
}

LAPILLI_TEST("失効は続きの番号で届き、受け取りが分かるまで何度でも同じものが届く") {
	SubjectLedger ledger(10);
	const auto one = ledger.keep(login("one")), two = ledger.keep(login("two")), three = ledger.keep(login("three"));
	for (const auto& each : {one, two, three}) LAPILLI_CHECK(ledger.watch("beta", each).has_value());
	LAPILLI_CHECK_EQ(shown(ledger.read("beta", 0)), "0:");
	one->revoked = true;
	LAPILLI_CHECK_EQ(shown(ledger.read("beta", 0)), "0:"); // まだ知らせに移していない
	ledger.settle();
	two->revoked = true;
	ledger.settle();
	ledger.settle(); // 二重に数えない
	LAPILLI_CHECK_EQ(shown(ledger.read("beta", 0)), "2: one two");
	LAPILLI_CHECK_EQ(shown(ledger.read("beta", 0)), "2: one two");
	LAPILLI_CHECK_EQ(shown(ledger.read("beta", 1)), "2: two");
	LAPILLI_CHECK_EQ(shown(ledger.read("beta", 2)), "2:");
	LAPILLI_CHECK_EQ(shown(ledger.read("beta", 1)), "refused"); // 受け取ったと言ったものは、もう無い
	LAPILLI_CHECK_EQ(shown(ledger.read("beta", 3)), "refused");
	LAPILLI_CHECK_EQ(ledger.watched().size(), std::size_t{1});
	three->revoked = true;
	ledger.settle();
	LAPILLI_CHECK_EQ(shown(ledger.read("beta", 2)), "3: three");
	LAPILLI_CHECK(!ledger.watching("beta"));
}

LAPILLI_TEST("見張りをやめる番号が、同じログインの新しい照会と行き違っても、新しい見張りは残る") {
	SubjectLedger ledger(10);
	const auto one = ledger.keep(login("one"));
	const auto first = ledger.watch("beta", one).value(), second = ledger.watch("beta", one).value();
	LAPILLI_CHECK(first != second);
	ledger.release("beta", {first});
	LAPILLI_CHECK(ledger.watching("beta"));
	ledger.release("beta", {second, 999});
	LAPILLI_CHECK(!ledger.watching("beta"));
	one->revoked = true;
	ledger.settle();
	LAPILLI_CHECK_EQ(shown(ledger.read("beta", 0)), "0:");
}

LAPILLI_TEST("見張りの上限には、受け取りの済んでいない失効も数える") {
	SubjectLedger ledger(2);
	const auto one = ledger.keep(login("one")), two = ledger.keep(login("two")), three = ledger.keep(login("three"));
	ledger.watch("beta", one);
	ledger.watch("beta", two);
	LAPILLI_CHECK(!ledger.watch("beta", three));
	LAPILLI_CHECK(ledger.watch("beta", one).has_value()); // もう入っているもの
	LAPILLI_CHECK(ledger.watch("gamma", ledger.keep(login("three", "gamma"))).has_value());
	one->revoked = true;
	ledger.settle();
	LAPILLI_CHECK(!ledger.watch("beta", three));
	ledger.read("beta", 1);
	LAPILLI_CHECK(ledger.watch("beta", three).has_value());
}

LAPILLI_TEST("ログアウトは、そのログインの証明だけを、全部の相手で失効させる") {
	SubjectLedger ledger(10);
	const auto beta = ledger.keep(login("one")), gamma = ledger.keep(login("one", "gamma")), other = ledger.keep(login("two")), foreign = ledger.keep(login("one", "beta", "delta"));
	ledger.end_login("alpha", "binding-one");
	ledger.end_login("nobody", "binding-two");
	LAPILLI_CHECK(beta->revoked && gamma->revoked && !other->revoked && !foreign->revoked);
	LAPILLI_CHECK(ledger.keep(login("one"))->revoked); // 同じログインには、もう戻らない
}

LAPILLI_TEST("サービスのセッションが終わると、出した証明は失効し、自分の見張りと番号は初めからになる") {
	SubjectLedger ledger(10);
	const auto from_alpha = ledger.keep(login("one"));
	const auto from_beta = ledger.keep(login("two", "alpha", "beta"));
	ledger.watch("beta", from_alpha);
	ledger.watch("alpha", from_beta);
	ledger.end_service("alpha");
	ledger.settle();
	LAPILLI_CHECK_EQ(shown(ledger.read("beta", 0)), "1: one");
	LAPILLI_CHECK(!from_beta->revoked);
	LAPILLI_CHECK(!ledger.watching("alpha"));
	LAPILLI_CHECK(ledger.find("alpha", from_alpha->id) == nullptr);
	ledger.end_service("beta");
	LAPILLI_CHECK_EQ(shown(ledger.read("beta", 0)), "0:");
}

LAPILLI_TEST("期限の過ぎたログインの控えは、見張られている間は残り、その後に消える") {
	SubjectLedger ledger(10);
	const auto id = login("one").id, unwatched = login("two").id;
	ledger.keep(login("two"));
	const auto number = ledger.watch("beta", ledger.keep(login("one"))).value();
	ledger.prune(1300, 300);
	LAPILLI_CHECK(ledger.find("alpha", unwatched) != nullptr); // 最後の証明が、まだ使える
	ledger.prune(1301, 300);
	LAPILLI_CHECK(ledger.find("alpha", unwatched) == nullptr);
	LAPILLI_CHECK(ledger.find("alpha", id) != nullptr);
	ledger.end_login("alpha", "binding-one");
	ledger.settle();
	LAPILLI_CHECK_EQ(shown(ledger.read("beta", 0)), "1: one"); // 期限の後のログアウトも届く
	ledger.release("beta", {number});
	ledger.prune(1301, 300);
	LAPILLI_CHECK(ledger.find("alpha", id) == nullptr);
}

// Domain: websocket-transport
// app/ws_inbox: 接続ごとの処理待ち行列。受信メッセージの上限と、上限を超えた後でも後始末が動くこと。

#include <string>
#include <vector>

#include "app/ws_inbox.hpp"
#include "lapilli/test/check.hpp"

using cr::app::WsInbox;

namespace {

using Push = WsInbox::Push;

// 取り出せるだけ取り出して動かす (WsChannel::drain と同じ回し方)。動かした数を返す。
std::size_t drain(WsInbox& inbox) {
	std::size_t ran = 0;
	while (auto task = inbox.take()) {
		(*task)();
		++ran;
	}
	return ran;
}

} // namespace

LAPILLI_TEST("the first task starts the drain and later ones only queue") {
	WsInbox inbox(4);
	std::vector<std::string> order;
	LAPILLI_CHECK(inbox.push([&] { order.push_back("open"); }, false) == Push::start_drain);
	LAPILLI_CHECK(inbox.push([&] { order.push_back("m1"); }, true) == Push::queued);
	LAPILLI_CHECK(inbox.push([&] { order.push_back("m2"); }, true) == Push::queued);
	LAPILLI_CHECK_EQ(drain(inbox), std::size_t{3});
	LAPILLI_CHECK(order == (std::vector<std::string>{"open", "m1", "m2"}));
	// 空になったら次の 1 つがまた drain を起動する。
	LAPILLI_CHECK(inbox.push([] {}, true) == Push::start_drain);
}

LAPILLI_TEST("messages over the limit are rejected and the count recovers as they run") {
	WsInbox inbox(2);
	LAPILLI_CHECK(inbox.push([] {}, true) == Push::start_drain);
	LAPILLI_CHECK(inbox.push([] {}, true) == Push::queued);
	// 上限は受信メッセージだけに掛かる。後始末は数えない。
	LAPILLI_CHECK(inbox.push([] {}, false) == Push::queued);
	LAPILLI_CHECK(inbox.push([] {}, true) == Push::rejected);
}

LAPILLI_TEST("the close task still runs after an overflow once the drain has stopped") {
	WsInbox inbox(1);
	int handled = 0;
	bool closed = false;
	LAPILLI_CHECK(inbox.push([&] { ++handled; }, true) == Push::start_drain);
	LAPILLI_CHECK(inbox.push([&] { ++handled; }, true) == Push::rejected);
	// worker が待ち行列を空にして drain を終える。接続が閉じるのはその後。
	LAPILLI_CHECK_EQ(drain(inbox), std::size_t{1});
	// 閉じたときの後始末は並び、止まっている drain を起動させる (ここで起動しないと後始末が走らない)。
	LAPILLI_CHECK(inbox.push([&] { closed = true; }, false) == Push::start_drain);
	LAPILLI_CHECK_EQ(drain(inbox), std::size_t{1});
	LAPILLI_CHECK(closed);
	LAPILLI_CHECK_EQ(handled, 1);
}

LAPILLI_TEST("after an overflow no later message is handled, even when there is room again") {
	WsInbox inbox(1);
	int handled = 0;
	LAPILLI_CHECK(inbox.push([&] { ++handled; }, true) == Push::start_drain);
	LAPILLI_CHECK(inbox.push([&] { ++handled; }, true) == Push::rejected);
	LAPILLI_CHECK_EQ(drain(inbox), std::size_t{1});
	// 抜けたメッセージの続きだけを処理しない。
	LAPILLI_CHECK(inbox.push([&] { ++handled; }, true) == Push::rejected);
	LAPILLI_CHECK_EQ(drain(inbox), std::size_t{0});
	LAPILLI_CHECK_EQ(handled, 1);
}

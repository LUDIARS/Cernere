// Domain: websocket-transport
// core/guest_slots: ws/guest-limits.ts と同じ上限。

#include "core/guest_slots.hpp"
#include "lapilli/test/check.hpp"

using cr::core::GuestLimits;
using cr::core::GuestSlots;

LAPILLI_TEST("per source limit, exactly at the limit is accepted") {
	GuestSlots slots(GuestLimits{2, 10, std::chrono::milliseconds(1), 16});
	LAPILLI_CHECK(slots.acquire("a"));
	LAPILLI_CHECK(slots.acquire("a"));
	LAPILLI_CHECK(!slots.acquire("a"));
	LAPILLI_CHECK(slots.acquire("b"));
	LAPILLI_CHECK_EQ(slots.size(), std::size_t{3});
}

LAPILLI_TEST("total limit") {
	GuestSlots slots(GuestLimits{5, 2, std::chrono::milliseconds(1), 16});
	LAPILLI_CHECK(slots.acquire("a"));
	LAPILLI_CHECK(slots.acquire("b"));
	LAPILLI_CHECK(!slots.acquire("c"));
}

LAPILLI_TEST("release returns the slot once; unknown release is a no-op") {
	GuestSlots slots(GuestLimits{1, 10, std::chrono::milliseconds(1), 16});
	LAPILLI_CHECK(slots.acquire("a"));
	slots.release("a");
	slots.release("a");
	slots.release("zzz");
	LAPILLI_CHECK_EQ(slots.size(), std::size_t{0});
	LAPILLI_CHECK(slots.acquire("a"));
}

LAPILLI_TEST("defaults match GUEST_LIMITS") {
	GuestLimits d;
	LAPILLI_CHECK_EQ(d.per_source, std::size_t{20});
	LAPILLI_CHECK_EQ(d.total, std::size_t{2000});
	LAPILLI_CHECK(d.lifetime == std::chrono::milliseconds(300000));
	LAPILLI_CHECK_EQ(d.max_message_bytes, std::size_t{16384});
}

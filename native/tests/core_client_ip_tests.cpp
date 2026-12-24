// Domain: authentication
// core/client_ip: http/client-ip.ts と http/listen-host.ts。

#include "core/client_ip.hpp"
#include "lapilli/test/check.hpp"

using namespace cr::core;

LAPILLI_TEST("normalize ip") {
	LAPILLI_CHECK(normalize_ip("::ffff:127.0.0.1") == std::optional<std::string>("127.0.0.1"));
	LAPILLI_CHECK(normalize_ip(" 10.0.0.1 ") == std::optional<std::string>("10.0.0.1"));
	LAPILLI_CHECK(normalize_ip("FE80::1") == std::optional<std::string>("fe80::1"));
	LAPILLI_CHECK(!normalize_ip("example.com"));
	LAPILLI_CHECK(!normalize_ip(""));
	LAPILLI_CHECK(!normalize_ip("1.2.3.256"));
}

LAPILLI_TEST("trusted proxies") {
	const auto set = read_trusted_proxies("127.0.0.1, ::1");
	LAPILLI_CHECK_EQ(set.size(), std::size_t{2});
	LAPILLI_CHECK(read_trusted_proxies("").empty());
	LAPILLI_CHECK_THROWS(read_trusted_proxies("127.0.0.1,,"));
	LAPILLI_CHECK_THROWS(read_trusted_proxies("proxy.local"));
}

LAPILLI_TEST("CF-Connecting-IP only from a trusted peer") {
	const std::set<std::string> trusted{"127.0.0.1"};
	LAPILLI_CHECK(resolve_client_ip("127.0.0.1", std::string_view("203.0.113.5"), trusted) == std::optional<std::string>("203.0.113.5"));
	LAPILLI_CHECK(resolve_client_ip("198.51.100.1", std::string_view("203.0.113.5"), trusted) == std::optional<std::string>("198.51.100.1"));
	LAPILLI_CHECK(resolve_client_ip("127.0.0.1", std::nullopt, trusted) == std::optional<std::string>("127.0.0.1"));
	LAPILLI_CHECK(!resolve_client_ip("127.0.0.1", std::string_view("garbage"), trusted, true));
}

LAPILLI_TEST("listen hosts") {
	LAPILLI_CHECK(read_listen_hosts("").empty());
	const auto hosts = read_listen_hosts("127.0.0.1, ::1, 127.0.0.1, localhost");
	LAPILLI_CHECK_EQ(hosts.size(), std::size_t{3});
	LAPILLI_CHECK_THROWS(read_listen_hosts("127.0.0.1,"));
	LAPILLI_CHECK_THROWS(read_listen_hosts("example.com"));
}

// tests/http/rate-limit-subject.test.ts と同じ期待値。
LAPILLI_TEST("rate limit subject: IPv4 as is, IPv6 /64, wide /24 and /48, anon") {
	using cr::core::rate_limit_subject;
	using cr::core::wide_rate_limit_subject;
	using S = std::optional<std::string>;
	LAPILLI_CHECK_EQ(rate_limit_subject(S("203.0.113.7")), std::string("203.0.113.7"));
	LAPILLI_CHECK_EQ(wide_rate_limit_subject(S("203.0.113.7")), std::string("203.0.113.0/24"));
	LAPILLI_CHECK_EQ(rate_limit_subject(S("2001:db8:1:2::1")), std::string("2001:db8:1:2::/64"));
	LAPILLI_CHECK_EQ(rate_limit_subject(S("2001:db8:1:2:ffff::9")), std::string("2001:db8:1:2::/64"));
	LAPILLI_CHECK(rate_limit_subject(S("2001:db8:1:3::1")) != std::string("2001:db8:1:2::/64"));
	LAPILLI_CHECK_EQ(rate_limit_subject(S("2001:db8::1")), std::string("2001:db8:0:0::/64"));
	LAPILLI_CHECK_EQ(rate_limit_subject(S("::1")), std::string("0:0:0:0::/64"));
	LAPILLI_CHECK_EQ(rate_limit_subject(S("64:ff9b::192.0.2.33")), std::string("64:ff9b:0:0::/64"));
	LAPILLI_CHECK_EQ(rate_limit_subject(S("2001:0DB8:00a0::1")), std::string("2001:db8:a0:0::/64"));
	LAPILLI_CHECK_EQ(wide_rate_limit_subject(S("2001:db8:1:2:aaaa::1")), std::string("2001:db8:1::/48"));
	LAPILLI_CHECK_EQ(rate_limit_subject(std::nullopt), std::string("anon"));
	LAPILLI_CHECK_EQ(rate_limit_subject(S("not-an-ip")), std::string("anon"));
	LAPILLI_CHECK_EQ(wide_rate_limit_subject(S("")), std::string("anon"));
}

// Domain: session-lifecycle
// io/redis を実際の Redis で: RESP の往復・SET EX / NX / GETDEL / EVAL・レート制限の Lua・URL。

#include <chrono>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>

#include "io/redis.hpp"
#include "lapilli/test/check.hpp"
#include "live_env.hpp"

using namespace cr;

static const test::RequireEnv require_env{"CR_TEST_REDIS_URL"};

namespace {

io::Redis& redis() {
	static io::Redis r(io::parse_redis_url(test::env_or_empty("CR_TEST_REDIS_URL"), std::nullopt));
	return r;
}

} // namespace

LAPILLI_TEST("url parsing") {
	const auto u = io::parse_redis_url("redis://user:p%40ss@cache.local:6380/3", std::nullopt);
	LAPILLI_CHECK_EQ(u.host, std::string("cache.local"));
	LAPILLI_CHECK_EQ(u.port, std::string("6380"));
	LAPILLI_CHECK_EQ(u.username, std::string("user"));
	LAPILLI_CHECK_EQ(u.password, std::string("p@ss"));
	LAPILLI_CHECK_EQ(u.db, 3);
	LAPILLI_CHECK_EQ(io::parse_redis_url("redis://:secret@127.0.0.1", 7).db, 7);
	LAPILLI_CHECK_EQ(io::parse_redis_url("redis://[::1]:6379", std::nullopt).host, std::string("::1"));
	LAPILLI_CHECK_THROWS_AS(io::parse_redis_url("rediss://x", std::nullopt), io::RedisError);
	LAPILLI_CHECK_THROWS_AS(io::parse_redis_url("http://x", std::nullopt), io::RedisError);
	LAPILLI_CHECK_THROWS_AS(io::parse_redis_url("redis://x/16", std::nullopt), io::RedisError);
}

LAPILLI_TEST("a server that never answers fails the command at the I/O deadline") {
	// 接続は OS が受け付けるが、accept も応答もしない相手。
	boost::asio::io_context io;
	boost::asio::ip::tcp::acceptor silent(io, boost::asio::ip::tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 0));
	io::RedisOptions options;
	options.io_timeout = std::chrono::milliseconds(300);
	io::Redis stalled(io::parse_redis_url("redis://127.0.0.1:" + std::to_string(silent.local_endpoint().port()), std::nullopt), options);
	const auto started = std::chrono::steady_clock::now();
	LAPILLI_CHECK_THROWS_AS(stalled.command({"PING"}), io::RedisError);
	LAPILLI_CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(5));
}

LAPILLI_TEST("resp parser: partial input, nil, arrays, limits") {
	io::RedisOptions o;
	std::size_t used = 0;
	LAPILLI_CHECK(!io::parse_reply("$5\r\nhel", used, o));
	auto bulk = io::parse_reply("$5\r\nhello\r\n+OK\r\n", used, o);
	LAPILLI_CHECK(bulk && bulk->str == "hello" && used == 11);
	auto nil = io::parse_reply("$-1\r\n", used, o);
	LAPILLI_CHECK(nil && nil->type == io::RedisReply::Type::nil);
	auto arr = io::parse_reply("*2\r\n:1\r\n$1\r\nx\r\n", used, o);
	LAPILLI_CHECK(arr && arr->elements.size() == 2 && arr->elements[0].integer == 1);
	o.max_bulk_bytes = 4;
	LAPILLI_CHECK_THROWS_AS(io::parse_reply("$5\r\nhello\r\n", used, o), io::RedisError);
	LAPILLI_CHECK_THROWS_AS(io::parse_reply("?x\r\n", used, o), io::RedisError);
	LAPILLI_CHECK_EQ(io::encode_command({"GET", "k"}), std::string("*2\r\n$3\r\nGET\r\n$1\r\nk\r\n"));
}

LAPILLI_TEST("set/get/getdel/del round trip with binary-safe values") {
	auto& r = redis();
	const std::string value = std::string("a\r\nb\0c", 6);
	r.set_ex("cr-test:k1", value, 60);
	LAPILLI_CHECK(r.get("cr-test:k1") == std::optional<std::string>(value));
	LAPILLI_CHECK(r.getdel("cr-test:k1") == std::optional<std::string>(value));
	LAPILLI_CHECK(!r.get("cr-test:k1"));
	LAPILLI_CHECK(r.set_ex_nx("cr-test:nx", "1", 60));
	LAPILLI_CHECK(!r.set_ex_nx("cr-test:nx", "2", 60));
	LAPILLI_CHECK_EQ(r.del({"cr-test:nx", "cr-test:missing"}), std::int64_t{1});
	const auto ttl = r.command({"TTL", "cr-test:k1"});
	LAPILLI_CHECK_EQ(ttl.integer, std::int64_t{-2});
}

LAPILLI_TEST("eval and errors") {
	auto& r = redis();
	const auto out = r.eval("return {KEYS[1], ARGV[1]}", {"k"}, {"v"});
	LAPILLI_CHECK(out.elements.size() == 2 && out.elements[1].str == "v");
	LAPILLI_CHECK_THROWS_AS(r.command({"NOT_A_COMMAND"}), io::RedisError);
	// エラー応答のあとも接続は使える。
	LAPILLI_CHECK(r.ping());
}

LAPILLI_TEST("large value") {
	auto& r = redis();
	const std::string big(3 * 1024 * 1024, 'z');
	r.set_ex("cr-test:big", big, 60);
	LAPILLI_CHECK(r.get("cr-test:big") == std::optional<std::string>(big));
	r.del({"cr-test:big"});
}

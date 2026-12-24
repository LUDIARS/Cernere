// Domain: session-lifecycle
// @spec Cernere セキュリティ設計書 / 5. Redis ステート管理
#include "io/redis.hpp"

#include <algorithm>
#include <chrono>

#ifndef _WIN32
#include <cerrno>
#include <poll.h>
#endif

#include <boost/asio/connect.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>

#include "lapilli/url.hpp"

namespace cr::io {

namespace asio = boost::asio;
using tcp = asio::ip::tcp;

struct Redis::Conn {
	asio::io_context io;
	tcp::socket socket{io};
	std::string buffer;
};

namespace {

// 1 行 (\r\n まで) を読む。足りなければ npos。
std::size_t line_end(std::string_view buf, std::size_t from) {
	const auto pos = buf.find("\r\n", from);
	return pos;
}

std::optional<std::int64_t> parse_int(std::string_view text) {
	if (text.empty() || text.size() > 20) return std::nullopt;
	std::size_t i = 0;
	bool neg = false;
	if (text[0] == '-') {
		neg = true;
		i = 1;
		if (text.size() == 1) return std::nullopt;
	}
	std::int64_t v = 0;
	for (; i < text.size(); ++i) {
		if (text[i] < '0' || text[i] > '9') return std::nullopt;
		if (v > (INT64_MAX - (text[i] - '0')) / 10) return std::nullopt;
		v = v * 10 + (text[i] - '0');
	}
	return neg ? -v : v;
}

std::optional<RedisReply> parse_at(std::string_view buf, std::size_t& pos, const RedisOptions& options, int depth) {
	if (depth > 8) throw RedisError("redis reply nested too deeply");
	if (pos >= buf.size()) return std::nullopt;
	const char kind = buf[pos];
	const auto end = line_end(buf, pos + 1);
	if (end == std::string_view::npos) {
		if (buf.size() - pos > 64 * 1024) throw RedisError("redis reply line too long");
		return std::nullopt;
	}
	const std::string_view line = buf.substr(pos + 1, end - pos - 1);
	RedisReply reply;
	switch (kind) {
	case '+':
		reply.type = RedisReply::Type::status;
		reply.str = std::string(line);
		pos = end + 2;
		return reply;
	case '-':
		reply.type = RedisReply::Type::error;
		reply.str = std::string(line);
		pos = end + 2;
		return reply;
	case ':': {
		const auto v = parse_int(line);
		if (!v) throw RedisError("redis protocol error");
		reply.type = RedisReply::Type::integer;
		reply.integer = *v;
		pos = end + 2;
		return reply;
	}
	case '$': {
		const auto len = parse_int(line);
		if (!len || *len < -1) throw RedisError("redis protocol error");
		if (*len == -1) {
			pos = end + 2;
			return reply; // nil
		}
		if (static_cast<std::uint64_t>(*len) > options.max_bulk_bytes) throw RedisError("redis reply too large");
		const std::size_t n = static_cast<std::size_t>(*len);
		const std::size_t start = end + 2;
		if (buf.size() < start + n + 2) return std::nullopt;
		if (buf.substr(start + n, 2) != "\r\n") throw RedisError("redis protocol error");
		reply.type = RedisReply::Type::bulk;
		reply.str = std::string(buf.substr(start, n));
		pos = start + n + 2;
		return reply;
	}
	case '*': {
		const auto count = parse_int(line);
		if (!count || *count < -1) throw RedisError("redis protocol error");
		if (*count == -1) {
			pos = end + 2;
			return reply;
		}
		if (static_cast<std::uint64_t>(*count) > options.max_array_elements) throw RedisError("redis reply too large");
		std::size_t cursor = end + 2;
		reply.type = RedisReply::Type::array;
		for (std::int64_t i = 0; i < *count; ++i) {
			auto element = parse_at(buf, cursor, options, depth + 1);
			if (!element) return std::nullopt;
			reply.elements.push_back(std::move(*element));
		}
		pos = cursor;
		return reply;
	}
	default:
		throw RedisError("redis protocol error");
	}
}

} // namespace

std::optional<RedisReply> parse_reply(std::string_view buffer, std::size_t& consumed, const RedisOptions& options) {
	std::size_t pos = 0;
	auto reply = parse_at(buffer, pos, options, 0);
	if (reply) consumed = pos;
	return reply;
}

std::string encode_command(const std::vector<std::string>& args) {
	std::string out = "*" + std::to_string(args.size()) + "\r\n";
	for (const auto& a : args) {
		out += "$" + std::to_string(a.size()) + "\r\n";
		out += a;
		out += "\r\n";
	}
	return out;
}

RedisUrl parse_redis_url(const std::string& url, std::optional<int> db_override) {
	// redis:// は WHATWG では special でないスキームなので、ioredis と同じ形を手で読む:
	// redis://[user[:pass]@]host[:port][/db]
	std::string_view rest = url;
	if (rest.rfind("rediss://", 0) == 0) throw RedisError("REDIS_URL with rediss:// (TLS) is not supported by this build");
	if (rest.rfind("redis://", 0) != 0) throw RedisError("REDIS_URL must start with redis://");
	rest.remove_prefix(8);
	const auto slash = rest.find('/');
	std::string_view authority = rest.substr(0, slash);
	std::string_view path = slash == std::string_view::npos ? std::string_view{} : rest.substr(slash + 1);
	if (const auto q = path.find_first_of("?#"); q != std::string_view::npos) path = path.substr(0, q);
	RedisUrl out;
	if (const auto at = authority.rfind('@'); at != std::string_view::npos) {
		const std::string_view userinfo = authority.substr(0, at);
		authority = authority.substr(at + 1);
		const auto colon = userinfo.find(':');
		const auto decode = [](std::string_view v) {
			return lapilli::url::decode_uri_component(v).value_or(std::string(v));
		};
		out.username = decode(userinfo.substr(0, colon));
		if (colon != std::string_view::npos) out.password = decode(userinfo.substr(colon + 1));
	}
	std::string_view host = authority;
	std::string_view port;
	if (!host.empty() && host.front() == '[') {
		const auto close = host.find(']');
		if (close == std::string_view::npos) throw RedisError("REDIS_URL is not a valid URL");
		if (close + 1 < host.size()) {
			if (host[close + 1] != ':') throw RedisError("REDIS_URL is not a valid URL");
			port = host.substr(close + 2);
		}
		host = host.substr(1, close - 1);
	} else if (const auto colon = host.rfind(':'); colon != std::string_view::npos) {
		port = host.substr(colon + 1);
		host = host.substr(0, colon);
	}
	if (!host.empty()) out.host = std::string(host);
	if (!port.empty()) {
		const auto v = parse_int(port);
		if (!v || *v < 1 || *v > 65535) throw RedisError("REDIS_URL port must be between 1 and 65535");
		out.port = std::string(port);
	}
	if (!path.empty()) {
		const auto v = parse_int(path);
		if (!v || *v < 0 || *v > 15) throw RedisError("REDIS_URL database must be an integer between 0 and 15");
		out.db = static_cast<int>(*v);
	}
	if (db_override) out.db = *db_override;
	return out;
}

Redis::Redis(RedisUrl url, RedisOptions options) : url_(std::move(url)), options_(options) {}
Redis::~Redis() = default;

namespace {

// プラットフォームごとの部分はここだけに置く。
#ifdef _WIN32
// 1 回の recv / send が戻るまでの上限。
void set_timeouts(tcp::socket& socket, std::chrono::milliseconds timeout) {
	const DWORD ms = static_cast<DWORD>(timeout.count());
	setsockopt(socket.native_handle(), SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof ms); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): Winsock の setsockopt は値を const char* で受け取る (§C2.5)
	setsockopt(socket.native_handle(), SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&ms), sizeof ms); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): Winsock の setsockopt は値を const char* で受け取る (§C2.5)
}

// 読める (書ける) ようになるまで wait_ms だけ待つ。なったら true、まだなら false。
bool poll_once(tcp::socket& socket, bool for_read, int wait_ms) {
	WSAPOLLFD fd{};
	fd.fd = socket.native_handle();
	fd.events = static_cast<SHORT>(for_read ? POLLRDNORM : POLLWRNORM);
	const int ready = WSAPoll(&fd, 1, wait_ms);
	if (ready < 0) {
		throw boost::system::system_error(boost::system::error_code(WSAGetLastError(), asio::error::get_system_category()));
	}
	return ready > 0;
}
#else
// 1 回の recv / send が戻るまでの上限。
void set_timeouts(tcp::socket& socket, std::chrono::milliseconds timeout) {
	timeval tv{};
	tv.tv_sec = static_cast<decltype(tv.tv_sec)>(timeout.count() / 1000);
	tv.tv_usec = static_cast<decltype(tv.tv_usec)>((timeout.count() % 1000) * 1000);
	setsockopt(socket.native_handle(), SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	setsockopt(socket.native_handle(), SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
}

// 読める (書ける) ようになるまで wait_ms だけ待つ。なったら true、まだなら false (シグナルでの中断も false)。
bool poll_once(tcp::socket& socket, bool for_read, int wait_ms) {
	pollfd fd{};
	fd.fd = socket.native_handle();
	fd.events = static_cast<short>(for_read ? POLLIN : POLLOUT);
	const int ready = ::poll(&fd, 1, wait_ms);
	if (ready < 0 && errno != EINTR) {
		throw boost::system::system_error(boost::system::error_code(errno, asio::error::get_system_category()));
	}
	return ready > 0;
}
#endif

// asio の同期 read / write は、SO_RCVTIMEO / SO_SNDTIMEO で EAGAIN が返ると POSIX では期限なしの poll で
// 待ち直すので、ソケットの期限だけでは止まった Redis で worker が塞がる。読む・書く前に、ここで期限まで待つ。
void wait_ready(tcp::socket& socket, bool for_read, std::chrono::milliseconds timeout) {
	const auto deadline = std::chrono::steady_clock::now() + timeout;
	for (;;) {
		const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
		if (left.count() <= 0) throw boost::system::system_error(asio::error::timed_out);
		const int wait_ms = static_cast<int>(std::min<std::chrono::milliseconds::rep>(left.count(), 60'000));
		if (poll_once(socket, for_read, wait_ms)) return;
	}
}

RedisReply round_trip(Redis::Conn& c, const std::vector<std::string>& args, const RedisOptions& options) {
	const std::string wire = encode_command(args);
	std::size_t sent = 0;
	while (sent < wire.size()) {
		wait_ready(c.socket, false, options.io_timeout);
		sent += c.socket.write_some(asio::buffer(wire.data() + sent, wire.size() - sent));
	}
	for (;;) {
		std::size_t consumed = 0;
		if (auto reply = parse_reply(c.buffer, consumed, options)) {
			c.buffer.erase(0, consumed);
			return std::move(*reply);
		}
		char chunk[16 * 1024];
		wait_ready(c.socket, true, options.io_timeout);
		const std::size_t n = c.socket.read_some(asio::buffer(chunk));
		if (c.buffer.size() + n > options.max_bulk_bytes + 64 * 1024) throw RedisError("redis reply too large");
		c.buffer.append(chunk, n);
	}
}

} // namespace

std::unique_ptr<Redis::Conn> Redis::acquire() {
	{
		std::lock_guard lock(mu_);
		if (!idle_.empty()) {
			auto c = std::move(idle_.back());
			idle_.pop_back();
			return c;
		}
		++open_;
	}
	auto c = std::make_unique<Conn>();
	try {
		tcp::resolver resolver(c->io);
		asio::connect(c->socket, resolver.resolve(url_.host, url_.port));
		c->socket.set_option(tcp::no_delay(true));
		set_timeouts(c->socket, options_.io_timeout);
		if (!url_.password.empty()) {
			std::vector<std::string> auth{"AUTH"};
			if (!url_.username.empty()) auth.push_back(url_.username);
			auth.push_back(url_.password);
			const auto r = round_trip(*c, auth, options_);
			if (r.type == RedisReply::Type::error) throw RedisError("redis AUTH failed");
		}
		if (url_.db != 0) {
			const auto r = round_trip(*c, {"SELECT", std::to_string(url_.db)}, options_);
			if (r.type == RedisReply::Type::error) throw RedisError("redis SELECT failed");
		}
	} catch (const boost::system::system_error& e) {
		std::lock_guard lock(mu_);
		--open_;
		throw RedisError(std::string("redis connection failed: ") + e.code().message());
	} catch (...) {
		std::lock_guard lock(mu_);
		--open_;
		throw;
	}
	return c;
}

void Redis::release(std::unique_ptr<Conn> conn) {
	std::lock_guard lock(mu_);
	if (conn && conn->buffer.empty() && idle_.size() < options_.max_connections) {
		idle_.push_back(std::move(conn));
	} else {
		--open_;
	}
}

RedisReply Redis::command(const std::vector<std::string>& args) {
	auto c = acquire();
	RedisReply reply;
	try {
		reply = round_trip(*c, args, options_);
	} catch (const boost::system::system_error& e) {
		{
			std::lock_guard lock(mu_);
			--open_;
		}
		// 接続は捨てる (途中まで読んだ応答が残っている可能性がある)。
		throw RedisError(std::string("redis I/O failed: ") + e.code().message());
	} catch (...) {
		std::lock_guard lock(mu_);
		--open_;
		throw;
	}
	release(std::move(c));
	if (reply.type == RedisReply::Type::error) throw RedisError("redis error: " + reply.str);
	return reply;
}

std::optional<std::string> Redis::get(const std::string& key) {
	auto r = command({"GET", key});
	if (r.type == RedisReply::Type::nil) return std::nullopt;
	if (r.type != RedisReply::Type::bulk) throw RedisError("redis GET: unexpected reply");
	return std::move(r.str);
}

void Redis::set_ex(const std::string& key, const std::string& value, std::int64_t ttl_secs) {
	command({"SET", key, value, "EX", std::to_string(ttl_secs)});
}

bool Redis::set_ex_nx(const std::string& key, const std::string& value, std::int64_t ttl_secs) {
	const auto r = command({"SET", key, value, "EX", std::to_string(ttl_secs), "NX"});
	return r.type == RedisReply::Type::status;
}

std::optional<std::string> Redis::getdel(const std::string& key) {
	auto r = command({"GETDEL", key});
	if (r.type == RedisReply::Type::nil) return std::nullopt;
	return std::move(r.str);
}

std::int64_t Redis::del(const std::vector<std::string>& keys) {
	if (keys.empty()) return 0;
	std::vector<std::string> args{"DEL"};
	args.insert(args.end(), keys.begin(), keys.end());
	return command(args).integer;
}

RedisReply Redis::eval(const std::string& script, const std::vector<std::string>& keys, const std::vector<std::string>& args) {
	std::vector<std::string> cmd{"EVAL", script, std::to_string(keys.size())};
	cmd.insert(cmd.end(), keys.begin(), keys.end());
	cmd.insert(cmd.end(), args.begin(), args.end());
	return command(cmd);
}

bool Redis::ping() {
	try {
		return command({"PING"}).str == "PONG";
	} catch (const RedisError&) {
		return false;
	}
}

} // namespace cr::io

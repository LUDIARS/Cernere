// Domain: session-lifecycle
// @spec Cernere セキュリティ設計書 / 5. Redis ステート管理
#pragma once
// Redis の最小クライアント (RESP2、同期、接続プール)。Node 版 (ioredis) が使う命令だけ:
// GET / SET (EX・PX・NX・KEEPTTL) / GETDEL / DEL / EVAL / SCAN、接続時の AUTH・SELECT。
// pub/sub・MULTI・pipeline は Node 版も使っていない。
//
// redis:// だけを受ける。rediss:// (TLS) は未対応で起動を拒否する (PORTING.md §7)。

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace cr::io {

class RedisError : public std::runtime_error {
public:
	explicit RedisError(const std::string& what) : std::runtime_error(what) {}
};

struct RedisReply {
	enum class Type { nil, status, error, integer, bulk, array } type = Type::nil;
	std::string str;       // status / error / bulk
	std::int64_t integer = 0;
	std::vector<RedisReply> elements;
};

struct RedisUrl {
	std::string host = "127.0.0.1";
	std::string port = "6379";
	std::string username;
	std::string password;
	int db = 0;
};
/** redis://[user[:pass]@]host[:port][/db]。REDIS_DB (0〜15) があれば db を上書き。不正は RedisError。 */
RedisUrl parse_redis_url(const std::string& url, std::optional<int> db_override);

struct RedisOptions {
	std::size_t max_connections = 8;
	std::chrono::milliseconds io_timeout{5000};
	/** 1 応答の上限 (bulk 1 本・配列の要素数)。外部入力として先に切る。 */
	std::size_t max_bulk_bytes = 64 * 1024 * 1024;
	std::size_t max_array_elements = 1'000'000;
};

// Thread-safety: thread-safe。1 回の呼び出しごとに接続を 1 本借りる。
class Redis {
public:
	Redis(RedisUrl url, RedisOptions options = {});
	~Redis();
	Redis(const Redis&) = delete;
	Redis& operator=(const Redis&) = delete;

	/** 1 命令。エラー応答 (-ERR ...) は RedisError。接続の失敗は RedisError (接続は捨てる)。 */
	RedisReply command(const std::vector<std::string>& args);

	std::optional<std::string> get(const std::string& key);
	/** SET key value EX ttl。 */
	void set_ex(const std::string& key, const std::string& value, std::int64_t ttl_secs);
	/** SET key value EX ttl NX。置けたら true。 */
	bool set_ex_nx(const std::string& key, const std::string& value, std::int64_t ttl_secs);
	std::optional<std::string> getdel(const std::string& key);
	std::int64_t del(const std::vector<std::string>& keys);
	RedisReply eval(const std::string& script, const std::vector<std::string>& keys, const std::vector<std::string>& args);
	bool ping();

	struct Conn;

private:
	std::unique_ptr<Conn> acquire();
	void release(std::unique_ptr<Conn> conn);

	RedisUrl url_;
	RedisOptions options_;
	std::mutex mu_;
	std::vector<std::unique_ptr<Conn>> idle_;
	std::size_t open_ = 0;
};

/** RESP2 の 1 応答を buffer の先頭から読む。足りなければ nullopt。consumed に読んだバイト数。上限超えは RedisError。 */
std::optional<RedisReply> parse_reply(std::string_view buffer, std::size_t& consumed, const RedisOptions& options);
/** 命令を RESP の配列に符号化する。 */
std::string encode_command(const std::vector<std::string>& args);

} // namespace cr::io

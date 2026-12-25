// Domain: persistence-migration
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 1. 依存の棚卸し (移行前 → 判断) / 移行後の C++ 依存 (閉じた許可リスト)
#pragma once
// libpq の接続プール (postgres.js の max:10 / idle_timeout:20 と同じ規模)。
// 値はテキスト形式でやり取りする (パラメータは型を付けずに送り、サーバが文脈から推論する。postgres.js と同じ)。
// 期限: 接続 10 秒、文 30 秒 (statement_timeout)、プールの空き待ち 10 秒。セッションの TimeZone は UTC。

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace cr::io {

class DbError : public std::runtime_error {
public:
	DbError(const std::string& message, std::string sqlstate) : std::runtime_error(message), sqlstate_(std::move(sqlstate)) {}
	[[nodiscard]] const std::string& sqlstate() const { return sqlstate_; }

private:
	std::string sqlstate_;
};

/** NULL は nullopt。 */
using PgValue = std::optional<std::string>;
using PgParams = std::vector<PgValue>;

struct PgRows {
	std::vector<std::string> columns;
	std::vector<std::vector<PgValue>> rows;

	[[nodiscard]] bool empty() const { return rows.empty(); }
	[[nodiscard]] std::size_t size() const { return rows.size(); }
	/** 列名で引く。列が無ければ std::out_of_range。 */
	[[nodiscard]] const PgValue& at(std::size_t row, std::string_view column) const;
};

class Database {
public:
	virtual ~Database() = default;
	virtual PgRows query(std::string_view sql, const PgParams& params = {}) = 0;
	/** BEGIN → fn → COMMIT。fn が例外なら ROLLBACK して再送出。 */
	virtual void transaction(const std::function<void(Database& tx)>& fn) = 0;
	/** 複文 (パラメータなし)。 */
	virtual void exec_script(std::string_view sql) = 0;
};

struct PgPoolOptions {
	std::size_t max_connections = 10;
	std::chrono::seconds acquire_timeout{10};
	int connect_timeout_sec = 10;
	int statement_timeout_ms = 30'000;
	/** 1 クエリの結果全体の上限 (外部入力として先に切る)。 */
	std::size_t max_result_bytes = 64 * 1024 * 1024;
	/** 送ったものに相手が応えないとき、切れたとみなすまで (TCP だけ)。0 は OS の決まり。 */
	int tcp_user_timeout_ms = 0;
};

// Thread-safety: thread-safe。1 回の呼び出しごとに接続を 1 本借りる。transaction の fn の中では、渡された tx を使う (pool を呼ぶと別の接続になる)。
class PgPool final : public Database {
public:
	explicit PgPool(std::string conninfo, PgPoolOptions options = {});
	~PgPool() override;
	PgPool(const PgPool&) = delete;
	PgPool& operator=(const PgPool&) = delete;

	PgRows query(std::string_view sql, const PgParams& params = {}) override;
	void transaction(const std::function<void(Database& tx)>& fn) override;
	void exec_script(std::string_view sql) override;
	bool ping();

	struct Conn;

private:
	std::unique_ptr<Conn> acquire();
	void release(std::unique_ptr<Conn> conn);

	std::string conninfo_;
	PgPoolOptions options_;
	std::mutex mu_;
	std::condition_variable cv_;
	std::vector<std::unique_ptr<Conn>> idle_;
	std::size_t open_ = 0;
};

/** 接続 1 本だけ。session の間だけ続くもの (advisory lock) を持つときに使う。切れたらつなぎ直さず、その後の呼び出しはすべて断る。 */
// Thread-safety: thread-safe。1 つずつ順に実行する。transaction の fn の中では、渡された tx だけを使う。
class PgSession final : public Database {
public:
	/** つながらなければ DbError。 */
	explicit PgSession(const std::string& conninfo, PgPoolOptions options = {});
	~PgSession() override;
	PgSession(const PgSession&) = delete;
	PgSession& operator=(const PgSession&) = delete;

	PgRows query(std::string_view sql, const PgParams& params = {}) override;
	void transaction(const std::function<void(Database& tx)>& fn) override;
	void exec_script(std::string_view sql) override;
	/** 最後に使ったとき、まだつながっていたか。 */
	[[nodiscard]] bool alive();

private:
	void use(const std::function<void(PgPool::Conn& conn)>& fn);

	const PgPoolOptions options_;
	std::mutex mu_;
	std::unique_ptr<PgPool::Conn> conn_; // 切れたら空にする
};

} // namespace cr::io

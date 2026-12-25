// Domain: persistence-migration
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 1. 依存の棚卸し (移行前 → 判断) / 移行後の C++ 依存 (閉じた許可リスト)
#include "io/pg.hpp"

#include <libpq-fe.h>

#include <utility>

namespace cr::io {

struct PgPool::Conn {
	PGconn* pg = nullptr;
	Conn() = default;
	Conn(const Conn&) = delete;
	Conn& operator=(const Conn&) = delete;
	~Conn() {
		if (pg != nullptr) PQfinish(pg);
	}
};

const PgValue& PgRows::at(std::size_t row, std::string_view column) const {
	for (std::size_t c = 0; c < columns.size(); ++c) {
		if (columns[c] == column) return rows.at(row).at(c);
	}
	throw std::out_of_range("no such column: " + std::string(column));
}

namespace {

std::string error_text(PGconn* pg) {
	std::string msg = pg != nullptr ? PQerrorMessage(pg) : "connection failed";
	while (!msg.empty() && (msg.back() == '\n' || msg.back() == ' ')) msg.pop_back();
	return msg;
}

[[noreturn]] void throw_result_error(PGresult* res, PGconn* pg) {
	std::string state;
	std::string primary;
	if (res != nullptr) {
		if (const char* s = PQresultErrorField(res, PG_DIAG_SQLSTATE)) state = s;
		if (const char* m = PQresultErrorField(res, PG_DIAG_MESSAGE_PRIMARY)) primary = m;
		PQclear(res);
	}
	if (primary.empty()) primary = error_text(pg);
	throw DbError(primary, state);
}

PgRows read_rows(PGresult* res, const PgPoolOptions& options) {
	PgRows out;
	const int nrows = PQntuples(res);
	const int ncols = PQnfields(res);
	std::size_t total = 0;
	for (int c = 0; c < ncols; ++c) out.columns.emplace_back(PQfname(res, c));
	out.rows.reserve(static_cast<std::size_t>(nrows));
	for (int r = 0; r < nrows; ++r) {
		std::vector<PgValue> row;
		row.reserve(static_cast<std::size_t>(ncols));
		for (int c = 0; c < ncols; ++c) {
			if (PQgetisnull(res, r, c) != 0) {
				row.emplace_back(std::nullopt);
				continue;
			}
			const auto len = static_cast<std::size_t>(PQgetlength(res, r, c));
			total += len;
			if (total > options.max_result_bytes) {
				PQclear(res);
				throw DbError("database result too large", "54000");
			}
			row.emplace_back(std::string(PQgetvalue(res, r, c), len));
		}
		out.rows.push_back(std::move(row));
	}
	return out;
}

PgRows run(PGconn* pg, std::string_view sql, const PgParams& params, const PgPoolOptions& options) {
	std::vector<const char*> values;
	std::vector<int> lengths;
	// 引数の数の上限は PostgreSQL の通信の形で決まっている (16 ビット)。
	if (params.size() > 65535) throw DbError("too many parameters", "54023");
	values.reserve(params.size());
	for (const auto& p : params) {
		// テキスト形式の引数は NUL で終わるので、途中に NUL があると手前までしか PostgreSQL へ届かず、
		// 検証した値と保存・照合される値が食い違う。PostgreSQL が text の NUL を拒むときと同じ SQLSTATE で断る。
		if (p && p->find('\0') != std::string::npos) {
			throw DbError("invalid byte sequence for encoding \"UTF8\": 0x00", "22021");
		}
		if (p && !std::in_range<int>(p->size())) throw DbError("parameter is too long", "54000");
		values.push_back(p ? p->c_str() : nullptr);
		lengths.push_back(p ? static_cast<int>(p->size()) : 0);
	}
	const std::string text(sql);
	PGresult* res = PQexecParams(pg, text.c_str(), static_cast<int>(params.size()), nullptr, values.data(),
	                             lengths.data(), nullptr, 0);
	if (res == nullptr) throw_result_error(nullptr, pg);
	const auto status = PQresultStatus(res);
	if (status != PGRES_TUPLES_OK && status != PGRES_COMMAND_OK) throw_result_error(res, pg);
	PgRows rows = status == PGRES_TUPLES_OK ? read_rows(res, options) : PgRows{};
	PQclear(res);
	return rows;
}

void run_script(PGconn* pg, std::string_view sql) {
	const std::string text(sql);
	PGresult* res = PQexec(pg, text.c_str());
	if (res == nullptr) throw_result_error(nullptr, pg);
	const auto status = PQresultStatus(res);
	if (status != PGRES_TUPLES_OK && status != PGRES_COMMAND_OK && status != PGRES_EMPTY_QUERY) throw_result_error(res, pg);
	PQclear(res);
}

class TxView final : public Database {
public:
	TxView(PGconn* pg, const PgPoolOptions& options) : pg_(pg), options_(options) {}
	PgRows query(std::string_view sql, const PgParams& params) override { return run(pg_, sql, params, options_); }
	void transaction(const std::function<void(Database&)>& fn) override { fn(*this); }
	void exec_script(std::string_view sql) override { run_script(pg_, sql); }

private:
	PGconn* pg_;
	const PgPoolOptions& options_;
};

std::unique_ptr<PgPool::Conn> connect(const std::string& conninfo, const PgPoolOptions& options) {
	auto c = std::make_unique<PgPool::Conn>();
	const char* keys[] = {"dbname", "connect_timeout", "client_encoding", "keepalives", "keepalives_idle",
	                      "keepalives_interval", "keepalives_count", "tcp_user_timeout", nullptr};
	const std::string timeout = std::to_string(options.connect_timeout_sec);
	const std::string unanswered = std::to_string(options.tcp_user_timeout_ms);
	const char* vals[] = {conninfo.c_str(), timeout.c_str(), "UTF8", "1", "30", "10", "3", unanswered.c_str(), nullptr};
	c->pg = PQconnectdbParams(keys, vals, 1);
	if (c->pg == nullptr || PQstatus(c->pg) != CONNECTION_OK) throw DbError("database connection failed: " + error_text(c->pg), "08001");
	// NOTICE を標準エラーへ流さない (migration の "already exists, skipping" が大量に出る)。
	PQsetNoticeProcessor(c->pg, [](void*, const char*) {}, nullptr);
	run_script(c->pg, "SET TIME ZONE 'UTC'; SET statement_timeout = " + std::to_string(options.statement_timeout_ms));
	return c;
}

void run_transaction(PGconn* pg, const PgPoolOptions& options, const std::function<void(Database&)>& fn) {
	try {
		run_script(pg, "BEGIN");
		TxView tx(pg, options);
		fn(tx);
		run_script(pg, "COMMIT");
	} catch (...) {
		if (PQtransactionStatus(pg) != PQTRANS_IDLE) {
			PGresult* r = PQexec(pg, "ROLLBACK");
			if (r != nullptr) PQclear(r);
		}
		throw;
	}
}

} // namespace

PgPool::PgPool(std::string conninfo, PgPoolOptions options) : conninfo_(std::move(conninfo)), options_(options) {}
PgPool::~PgPool() = default;

std::unique_ptr<PgPool::Conn> PgPool::acquire() {
	std::unique_lock lock(mu_);
	const auto deadline = std::chrono::steady_clock::now() + options_.acquire_timeout;
	for (;;) {
		if (!idle_.empty()) {
			auto c = std::move(idle_.back());
			idle_.pop_back();
			lock.unlock();
			if (PQstatus(c->pg) == CONNECTION_OK) return c;
			lock.lock();
			--open_;
			continue;
		}
		if (open_ < options_.max_connections) break;
		if (cv_.wait_until(lock, deadline) == std::cv_status::timeout && idle_.empty() && open_ >= options_.max_connections) {
			throw DbError("database pool exhausted", "53300");
		}
	}
	++open_;
	lock.unlock();
	try {
		return connect(conninfo_, options_);
	} catch (...) {
		{
			std::lock_guard g(mu_);
			--open_;
		}
		cv_.notify_one();
		throw;
	}
}

void PgPool::release(std::unique_ptr<Conn> conn) {
	{
		std::lock_guard lock(mu_);
		if (conn && PQstatus(conn->pg) == CONNECTION_OK && PQtransactionStatus(conn->pg) == PQTRANS_IDLE) {
			idle_.push_back(std::move(conn));
		} else {
			--open_;
		}
	}
	cv_.notify_one();
}

PgRows PgPool::query(std::string_view sql, const PgParams& params) {
	auto c = acquire();
	try {
		auto rows = run(c->pg, sql, params, options_);
		release(std::move(c));
		return rows;
	} catch (...) {
		release(std::move(c));
		throw;
	}
}

void PgPool::exec_script(std::string_view sql) {
	auto c = acquire();
	try {
		run_script(c->pg, sql);
		release(std::move(c));
	} catch (...) {
		release(std::move(c));
		throw;
	}
}

void PgPool::transaction(const std::function<void(Database&)>& fn) {
	auto c = acquire();
	try {
		run_transaction(c->pg, options_, fn);
		release(std::move(c));
	} catch (...) {
		release(std::move(c));
		throw;
	}
}

bool PgPool::ping() {
	try {
		const auto rows = query("SELECT 1 AS ok");
		return !rows.empty() && rows.at(0, "ok") == std::optional<std::string>("1");
	} catch (const DbError&) {
		return false;
	}
}

PgSession::PgSession(const std::string& conninfo, PgPoolOptions options) : options_(options), conn_(connect(conninfo, options)) {}
PgSession::~PgSession() = default;

void PgSession::use(const std::function<void(PgPool::Conn& conn)>& fn) {
	const std::lock_guard lock(mu_);
	if (!conn_) throw DbError("the database session is closed", "08003");
	try {
		fn(*conn_);
	} catch (...) {
		if (PQstatus(conn_->pg) != CONNECTION_OK) conn_.reset();
		throw;
	}
}

PgRows PgSession::query(std::string_view sql, const PgParams& params) {
	PgRows rows;
	use([&](PgPool::Conn& conn) { rows = run(conn.pg, sql, params, options_); });
	return rows;
}

void PgSession::transaction(const std::function<void(Database&)>& fn) {
	use([&](PgPool::Conn& conn) { run_transaction(conn.pg, options_, fn); });
}

void PgSession::exec_script(std::string_view sql) {
	use([&](PgPool::Conn& conn) { run_script(conn.pg, sql); });
}

bool PgSession::alive() {
	const std::lock_guard lock(mu_);
	return conn_ != nullptr;
}

} // namespace cr::io

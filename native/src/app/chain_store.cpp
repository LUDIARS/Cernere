// Domain: process-chain
// @spec チェーンの運び / 保存
#include "app/chain_store.hpp"

#include "core/log.hpp"

namespace cr::app::chain {

namespace {

// 二つの整数で引く lock は、ほかで使っている一つの整数の lock と重ならない。データベースごとに別になる。
const io::PgParams lock_key{"1129467474", "1"}; // "CRNR"、チェーンの記録

} // namespace

bool DatabaseStore::open() {
	if (!session_ || !session_->alive()) {
		// 電源や network が落ちた相手の lock は、DB の側が約 60 秒で外す。こちらは、それより先に切れたと分かるようにする。
		io::PgPoolOptions options;
		options.tcp_user_timeout_ms = 20'000;
		session_ = std::make_unique<io::PgSession>(conninfo_, options);
		session_->exec_script("SET tcp_keepalives_idle = 30; SET tcp_keepalives_interval = 10; SET tcp_keepalives_count = 3");
	}
	return session_->query("SELECT pg_try_advisory_lock($1::int, $2::int) AS ok", lock_key).at(0, "ok") == "t";
}

bool DatabaseStore::held() {
	try {
		return !session_->query("SELECT 1 FROM pg_locks WHERE locktype = 'advisory' AND classid = $1::int::oid AND objid = $2::int::oid AND objsubid = 2 "
		                        "AND pid = pg_backend_pid() AND granted AND database = (SELECT oid FROM pg_database WHERE datname = current_database())",
		                        lock_key).empty();
	} catch (const io::DbError&) {
		return session_->alive(); // 遅いだけなら、lock は残っている
	}
}

void DatabaseStore::save(const portus::ChainRecord& record) {
	session_->query("INSERT INTO process_chains (service, chain, call, record) VALUES ($1, $2, $3, $4::jsonb) "
	                "ON CONFLICT (service, chain, call) DO UPDATE SET record = EXCLUDED.record, updated_at = now()",
	                {record.key.service, record.key.chain, record.key.call, portus::to_json(record).dump()});
}

void DatabaseStore::forget(const portus::ChainKey& key) {
	session_->query("DELETE FROM process_chains WHERE service = $1 AND chain = $2 AND call = $3", {key.service, key.chain, key.call});
}

std::vector<portus::ChainRecord> DatabaseStore::load() {
	// 期限は長くて 1 日、終わってから残すのも 1 日と少し。3 日触れていなければ、もう誰も読まない。
	session_->query("DELETE FROM process_chains WHERE updated_at < now() - interval '3 days'");
	std::vector<portus::ChainRecord> out;
	for (const auto& row : session_->query("SELECT record::text FROM process_chains").rows) {
		auto parsed = portus::parse_chain_record(portus::Json::parse(row.at(0).value_or("{}")));
		if (parsed.value) {
			out.push_back(std::move(*parsed.value));
		} else {
			core::log::warn("[chain] a stored record could not be read: " + parsed.problem);
		}
	}
	return out;
}

} // namespace cr::app::chain

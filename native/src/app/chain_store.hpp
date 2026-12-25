// Domain: process-chain
// @spec チェーンの運び / 保存
#pragma once
// 再起動の後も残すチェーンの記録 (process_chains)。受付 (Desk) が、変わるたびに全体を書き直す。

#include <vector>

#include "io/pg.hpp"
#include "portus/chain_host.hpp"

namespace cr::app::chain {

class Store {
public:
	virtual ~Store() = default;
	virtual void save(const portus::ChainRecord& record) = 0;
	virtual void forget(const portus::ChainKey& key) = 0;
	/** 残っている記録。読めないものは飛ばす。 */
	virtual std::vector<portus::ChainRecord> load() = 0;
};

// Thread-safety: thread-safe (状態を持たない)。
class DatabaseStore final : public Store {
public:
	explicit DatabaseStore(io::Database& db) : db_(db) {}
	void save(const portus::ChainRecord& record) override;
	void forget(const portus::ChainKey& key) override;
	/** 長く触れていない記録は、読む前に消す (知らない操作の記録が残り続けないように)。 */
	std::vector<portus::ChainRecord> load() override;

private:
	io::Database& db_;
};

} // namespace cr::app::chain

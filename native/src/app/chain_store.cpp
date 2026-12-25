// Domain: process-chain
// @spec チェーンの運び / 保存
#include "app/chain_store.hpp"

#include "core/log.hpp"

namespace cr::app::chain {

void DatabaseStore::save(const portus::ChainRecord& record) {
	db_.query("INSERT INTO process_chains (service, chain, call, record) VALUES ($1, $2, $3, $4::jsonb) "
	          "ON CONFLICT (service, chain, call) DO UPDATE SET record = EXCLUDED.record, updated_at = now()",
	          {record.key.service, record.key.chain, record.key.call, portus::to_json(record).dump()});
}

void DatabaseStore::forget(const portus::ChainKey& key) {
	db_.query("DELETE FROM process_chains WHERE service = $1 AND chain = $2 AND call = $3", {key.service, key.chain, key.call});
}

std::vector<portus::ChainRecord> DatabaseStore::load() {
	// 期限は長くて 1 日、終わってから残すのも 1 日と少し。3 日触れていなければ、もう誰も読まない。
	db_.query("DELETE FROM process_chains WHERE updated_at < now() - interval '3 days'");
	std::vector<portus::ChainRecord> out;
	for (const auto& row : db_.query("SELECT record::text FROM process_chains").rows) {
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

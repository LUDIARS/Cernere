// Domain: service-link
// @spec サービス間の接続の API / 相手の一覧
#include "wire/service_book.hpp"

#include <utility>

#include "app/auth_code.hpp"
#include "app/command_util.hpp"
#include "portus/crypto.hpp"

namespace cr::wire {

namespace {

std::vector<std::string> texts(const lapilli::json::Json& list) {
	return list.is_array() ? list.get<std::vector<std::string>>() : std::vector<std::string>();
}

portus::Json json_texts(const std::vector<std::string>& values) {
	portus::Json out = portus::Json::array();
	for (const auto& value : values) out.push_back(value);
	return out;
}

} // namespace

ServiceBook ServiceBook::load(io::Database& db) {
	// 1 つの文で読むので、登録・鍵・組はどれも同じ時点のもの。
	const auto rows = db.query(
	    "SELECT (SELECT coalesce(jsonb_agg(jsonb_build_object('key', p.key, 'client', p.client_id, 'service', p.storage_slug, 'generation', p.credential_generation, "
	    "'schema', p.schema_definition, 'keys', k.fingerprints)), '[]') FROM managed_projects p JOIN "
	    "(SELECT project_key, jsonb_agg(fingerprint ORDER BY fingerprint) AS fingerprints FROM service_transport_keys "
	    "WHERE revoked_at IS NULL AND expires_at > now() GROUP BY project_key) k ON k.project_key = p.key WHERE p.is_active)::text, "
	    "(SELECT coalesce(jsonb_agg(jsonb_build_array(from_project_key, to_project_key, bidirectional)), '[]') FROM relay_pairs WHERE is_active)::text");
	const auto services = app::cmd::parse_jsonb(rows.rows.at(0)[0]), pairs = app::cmd::parse_jsonb(rows.rows.at(0)[1]);
	ServiceBook book;
	std::map<std::string, std::string> names; // project の key → サービスの名前
	for (const auto& row : services) {
		const auto name = row.at("service").get<std::string>();
		if (name == own_service) continue; // 自分の名前を名乗る登録は、相手として扱わない
		names.emplace(row.at("key").get<std::string>(), name);
		book.services_.emplace(name, LinkedService{row.at("key").get<std::string>(), row.at("client").get<std::string>(), row.at("generation").get<std::int64_t>(), texts(row.at("keys")),
		                                          texts(app::declared_service_scopes(row.at("schema"))), {}, portus::hex(portus::sha256(row.at("schema").dump()))});
	}
	const auto allow = [&](const std::string& from, const std::string& to) {
		const auto caller = names.find(from), callee = names.find(to);
		if (caller != names.end() && callee != names.end() && caller != callee) book.services_.at(caller->second).calls.insert(callee->second);
	};
	for (const auto& pair : pairs) {
		const auto from = pair.at(0).get<std::string>(), to = pair.at(1).get<std::string>();
		allow(from, to);
		if (pair.at(2).get<bool>()) allow(to, from);
	}
	return book;
}

const LinkedService* ServiceBook::find(std::string_view service) const {
	const auto found = services_.find(service);
	return found == services_.end() ? nullptr : &found->second;
}

bool ServiceBook::may_call(std::string_view from, std::string_view to) const {
	const auto* caller = find(from);
	return caller != nullptr && (to == own_service || caller->calls.contains(to));
}

portus::Json ServiceBook::view(std::string_view service, const std::vector<core::paseto::VerifyKey>& signing_keys) const {
	portus::Json keys = portus::Json::array(), peers = portus::Json::array();
	for (const auto& key : signing_keys) keys.push_back(portus::Json::object({{"kid", key.kid}, {"publicKey", portus::base64_encode(key.public_key)}}));
	for (const auto& [name, peer] : services_) {
		const bool inbound = may_call(name, service), outbound = may_call(service, name);
		if (!inbound && !outbound) continue;
		peers.push_back(portus::Json::object({{"service", name},
		                                      {"keys", json_texts(peer.keys)},
		                                      {"generation", peer.generation},
		                                      {"inbound", inbound},
		                                      {"outbound", outbound},
		                                      {"scopes", json_texts(peer.scopes)}}));
	}
	auto out = portus::Json::object({{"signingKeys", std::move(keys)}, {"peers", std::move(peers)}});
	out.set("revision", portus::hex(portus::sha256(out.dump())));
	return out;
}

portus::ServiceRegister ServiceBook::own(const std::vector<core::paseto::VerifyKey>& signing_keys) const {
	portus::ServiceRegister out;
	for (const auto& key : signing_keys) out.signing_keys.push_back({key.kid, key.public_key});
	for (const auto& [name, peer] : services_) out.peers.push_back({name, peer.keys, peer.generation, true, false, peer.scopes});
	return out;
}

} // namespace cr::wire

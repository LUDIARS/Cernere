// Domain: service-link
// @spec Cr 業務委託 / 信頼設定と接続の確認
#include "wire/delegation_internal.hpp"

#include <set>

namespace cr::wire::delegation {
namespace {

std::int64_t integer(const Json& input, const char* name, std::int64_t largest = 9007199254740991LL) {
	const auto& value = input.at(name);
	require(value.is_number_integer() && value >= 0 && value <= largest, 503);
	return value.get<std::int64_t>();
}

Policy parse_policy(const std::string& raw) {
	const auto p = lapilli::json::parse_strict(raw, {{8192, 128, 6}});
	require(p.is_object() && p.size() == 21 && field(p, "v") == "cc.business.v2", 503);
	Policy policy{field(p, "service"), field(p, "peerKey"), field(p, "recipient"), field(p, "recipientKey"),
	              field(p, "site"), field(p, "runner"), field(p, "provider"), field(p, "model"),
	              integer(p, "revision"), integer(p, "maxMicros"), integer(p, "maxUses"),
	              field(p, "profile"), field(p, "project"), field(p, "contract"), field(p, "dataClass"),
	              field(p, "currency"), field(p, "resource"), field(p, "actor"), field(p, "senderId"), {}};
	const auto& ops = p.at("operations");
	require(ops.is_object(), 503);
	std::set<std::pair<int, int>> seen;
	for (const auto& [scope, item] : ops.items()) {
		require(ordinary(scope) && item.is_object() && item.size() == 2, 503);
		const auto code = std::pair{static_cast<int>(integer(item, "operation", 65535)),
		                            static_cast<int>(integer(item, "version", 65535))};
		require(seen.insert(code).second, 503);
		policy.operations.emplace(scope, code);
	}
	return policy;
}

} // namespace

std::unique_ptr<Authority> configured(const core::EnvSource& env, io::Database& db,
                                       app::SessionStore& sessions, const app::Config& config) {
	const auto raw = env("CERNERE_DELEGATION_POLICY");
	if (!raw) return {};
	try {
		require(config.service_link && config.service_link->port.has_value(), 503);
		auto authority = std::make_unique<Authority>(db, sessions, config, parse_policy(*raw));
		// Only the normal migration runner installs the ledger. Never initialise it here.
		require(db.query("SELECT version FROM public._migrations WHERE version='093_business_delegation'").size() == 1, 503);
		db.query("SELECT id,owner_id,consent,connection_id,epoch,binding,operator_digest,ticket_digest,ticket_until,"
		         "revoked_at FROM cr_delegation LIMIT 0");
		db.query("SELECT ref,grant_id,request_id,signed_request,consumed_at FROM cr_operation_proof LIMIT 0");
		return authority;
	} catch (const std::exception&) {
		throw core::ConfigError("Invalid CERNERE_DELEGATION_POLICY or unavailable delegation ledger");
	}
}

Json Authority::transport(const Peer& peer, const std::string& action, const std::string& payload) {
	require(peer.live() && channel(peer.id()) == peer.link_ && peer.link_->service == policy_.sender &&
	        peer.link_->fingerprint == policy_.sender_key, 401);
	const auto in = lapilli::json::parse_strict(payload, {{8192, 16, 3}});
	require(in.is_object() && field(in, "v") == "cc.business.v2", 400);
	if (action == "channel") {
		require(in.size() == 1, 400);
		return Json{{"connectionId", peer.id()}, {"senderId", policy_.sender_id}};
	}
	const auto id = field(in, "consentId");
	require(uuid(id), 400);
	if (action == "ticket") {
		require(in.size() == 2, 400);
		return Json{{"ticket", ticket(peer, id)}};
	}
	require(action == "prepare_resume" && in.size() == 3, 400);
	prepare_resume(peer, id, field(in, "ticket"));
	return Json{{"connectionId", peer.id()}, {"senderId", policy_.sender_id}};
}

} // namespace cr::wire::delegation

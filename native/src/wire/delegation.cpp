// Domain: service-link
// @spec Cr 業務認可の候補
#include "wire/delegation_internal.hpp"

#include "core/integer.hpp"
#include "wire/service_book.hpp"

namespace cr::wire::delegation {
namespace {

std::int64_t timestamp(const Json& token, const char* key) {
	const auto t = core::parse_iso8601(field(token, key));
	require(t && *t > 0, 401);
	return *t;
}

} // namespace

std::string Authority::Peer::id() const { return link_->id; }
bool Authority::Peer::live() const { return link_ && link_->live(); }

std::shared_ptr<Authority::Link> Authority::channel(const std::string& id) {
	const std::lock_guard lock(mutex_);
	const auto it = links_.find(id);
	return it == links_.end() ? nullptr : it->second;
}

Authority::Peer Authority::authenticate(const celeritas::Credentials& c) {
	require(c.route == celeritas::Route::Remote && c.connection_open() && config_.paseto, 401);
	require((c.connected_service == policy_.sender && c.connected_key == policy_.sender_key) ||
	        (c.connected_service == policy_.audience && c.connected_key == policy_.receiver_key));
	portus::ServiceTrust trust{own_service};
	require(trust.replace(ServiceBook::load(db_).own(config_.paseto->verify_keys)) &&
	        trust.service_for_key(c.connected_key) == c.connected_service &&
	        trust.accepts({c.service_auth, c.connected_service, c.connected_key}), 401);
	const auto token = verified(*config_.paseto, c.service_auth, own_service, "service");
	const auto generation = token.at("gen").dump();
	const std::lock_guard lock(mutex_);
	const auto now = Clock::now();
	const auto ttl = std::min<std::int64_t>(15000, timestamp(token, "exp") - core::now_ms());
	require(ttl > 0 && c.connection_open(), 401);
	const auto until = now + std::chrono::milliseconds(ttl);
	std::erase_if(links_, [now](const auto& item) { return item.second->until.load() + std::chrono::minutes(5) <= now; });
	for (const auto& [id, link] : links_) {
		if (link->connection.lock() == c.connection.lock() && link->live()) {
			require(link->generation == generation && link->service == c.connected_service && link->fingerprint == c.connected_key);
			link->until.store(until);
			return Peer(link);
		}
	}
	require(links_.size() < 4096, 503);
	auto link = std::make_shared<Link>();
	link->connection = c.connection;
	link->service = c.connected_service;
	link->fingerprint = c.connected_key;
	link->generation = generation;
	link->id = app::random_uuid();
	link->until.store(until);
	require(links_.emplace(link->id, link).second, 503);
	return Peer(link);
}

// The row lock orders revocation, issuance, consumption and reconnect. No
// decision is authorized by the signed object alone, even after a restart.
Authority::Grant Authority::current(io::Database& tx, const std::string& id, bool reconnect) {
	require(uuid(id), 400);
	require(config_.paseto.has_value(), 503);
	const auto row = tx.query("SELECT owner_id, consent, connection_id, epoch, binding FROM cr_delegation "
	                          "WHERE id=$1 AND revoked_at IS NULL FOR UPDATE", {id});
	require(row.size() == 1, 401);
	auto consent = verified(*config_.paseto, *row.at(0, "consent"), consent_audience, "delegation_consent");
	const auto user = *row.at(0, "owner_id");
	require(consent.at("sub") == user && consent.at("grantId") == id && ordinary(field(consent, "scope")));
	require(policy_.operations.contains(field(consent, "scope")));
	const auto code = policy_.operations.at(field(consent, "scope"));
	require(consent.at("operation") == code.first && consent.at("version") == code.second);
	const auto snapshot = facts(tx, user);
	for (const auto& [name, value] : snapshot.items()) require(consent.at(name) == value, 401);
	const auto connection = *row.at(0, "connection_id");
	const auto epoch = core::require_integer<std::int64_t>(*row.at(0, "epoch"));
	const auto expires = timestamp(consent, "exp");
	const auto now = core::now_ms();
	require(expires > now && timestamp(consent, "iat") <= now && expires <= timestamp(consent, "authUntil"), 401);
	require(epoch > 0, 401);
	if (epoch == 1) {
		require(consent.at("connectionId") == connection && !row.at(0, "binding"));
	} else {
		const auto binding = verified(*config_.paseto, row.at(0, "binding").value_or(""), consent_audience, "delegation_binding");
		require(binding.at("grantId") == id && binding.at("epoch") == epoch && binding.at("connectionId") == connection);
	}
	auto link = channel(connection);
	require(link && link->service == policy_.sender && link->fingerprint == policy_.sender_key &&
	        consent.at("senderGeneration") == link->generation, 401);
	Grant grant{std::move(consent), connection, epoch, expires, std::move(link)};
	if (!reconnect) grant.check();
	return grant;
}

} // namespace cr::wire::delegation

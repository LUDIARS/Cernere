// Domain: service-link
// @spec Cr 業務認可の候補
#include "wire/delegation_internal.hpp"

namespace cr::wire::delegation {

void Authority::invalidate(const std::string& id) {
	const std::lock_guard lock(mutex_);
	if (const auto it = permits_.find(id); it != permits_.end()) {
		if (const auto permit = it->second.lock()) permit->store(false);
		permits_.erase(it);
	}
}

Authority::~Authority() {
	for (const auto& [id, link] : links_) link->until.store({});
}

celeritas::Caller Authority::caller(const Peer& peer, const std::string& id) {
	celeritas::Caller out;
	transaction(db_, [&](io::Database& tx) {
		const auto grant = current(tx, id);
		require(peer.link_ == grant.link);
		const std::lock_guard lock(mutex_);
		std::erase_if(permits_, [](const auto& item) { return item.second.expired(); });
		auto active = permits_[id].lock();
		if (!active) {
			active = std::make_shared<std::atomic_bool>(true);
			permits_[id] = active;
		}
		out.service = policy_.sender;
		out.subject = id;
		const auto deadline = std::min(peer.link_->until.load(), Clock::now() + std::chrono::milliseconds(grant.expires - core::now_ms()));
		out.authorized_until = deadline;
		out.authorize = [active, peer, deadline](celeritas::SubjectUse) {
			return active->load() && peer.live() && Clock::now() < deadline;
		};
	});
	return out;
}

std::string Authority::ticket(const Peer& peer, const std::string& id) {
	std::string next;
	transaction(db_, [&](io::Database& tx) {
		const auto grant = current(tx, id);
		require(peer.link_ == grant.link);
		const auto now = core::now_ms();
		const auto until = std::min(now + 300000, grant.expires);
		next = core::paseto::sign(*config_.paseto,
		    Json{{"kind", "delegation_reconnect"}, {"aud", consent_audience}, {"grantId", id},
		         {"connectionId", peer.id()}, {"epoch", grant.epoch}, {"jti", app::random_uuid()},
		         {"iat", core::to_iso8601(now)}, {"exp", core::to_iso8601(until)}});
		tx.query("UPDATE cr_delegation SET ticket_digest=$2,ticket_until=$3 WHERE id=$1",
		         {id, lapilli::crypto::sha256_hex(next), core::to_iso8601(until)});
		grant.check();
	});
	return next;
}

void Authority::prepare_resume(const Peer& peer, const std::string& id, const std::string& previous) {
	require(peer.live() && channel(peer.id()) == peer.link_ && peer.link_->service == policy_.sender &&
	        peer.link_->fingerprint == policy_.sender_key);
	const auto hash = lapilli::crypto::sha256_hex(previous);
	transaction(db_, [&](io::Database& tx) {
		const auto grant = current(tx, id, true);
		require(grant.consent.at("senderGeneration") == peer.link_->generation);
		const auto ticket = verified(*config_.paseto, previous, consent_audience, "delegation_reconnect");
		require(ticket.at("grantId") == id && ticket.at("epoch") == grant.epoch &&
		        ticket.at("connectionId") == grant.channel_id && peer.id() != grant.channel_id && !grant.link->live());
		require(!tx.query("SELECT id FROM cr_delegation WHERE id=$1 AND ticket_digest=$2 AND ticket_until>clock_timestamp()",
		                  {id, hash}).empty(), 401);
	});
	const std::lock_guard lock(mutex_);
	const auto now = Clock::now();
	std::erase_if(pending_, [now](const auto& item) { return item.second.until <= now; });
	require(pending_.size() < 4096 && pending_.emplace(id, Pending{peer.id(), hash, now + std::chrono::seconds(15)}).second, 409);
}

} // namespace cr::wire::delegation

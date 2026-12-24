// Domain: message-relay
// @spec peer relay (サービス間直接 WS 通信) / Cernere 側のコマンド
#include "app/project_dispatch.hpp"
#include "app/user_session.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include <memory>
#include <mutex>

namespace cr::app {
namespace {
// The endpoint directory and one-use challenges live with the dispatcher, like relay-service.ts.
struct PeerChallenge {
	std::string issuer, target;
	std::int64_t expires_at;
};
struct PeerDirectory {
	std::mutex mutex;
	std::map<std::string, std::string> endpoints;
	std::map<std::string, PeerChallenge> pending;
	Json request(ProjectCommandContext &ctx, const std::string &target, const std::string &user) {
		auto &issuer = ctx.project_key;
		if (target == issuer ||
		    ctx.db
		        .query("SELECT 1 FROM relay_pairs WHERE is_active AND ((from_project_key=$1 AND to_project_key=$2) OR "
		               "(from_project_key=$2 AND to_project_key=$1 AND bidirectional)) LIMIT 1",
		               {issuer, target})
		        .empty())
			throw AppError(403, "relay pair " + issuer + " → " + target + " is not registered or inactive");
		if (!ctx.db
		         .query("SELECT 1 FROM user_data_optouts WHERE user_id=$1 AND service_id IN ($2,$3) AND "
		                "category_key NOT LIKE 'consent:%' LIMIT 1",
		                {user, issuer, target})
		         .empty())
			throw AppError(403, "user " + user + " has opted out of data sharing with one of " + issuer + "/" + target);
		std::lock_guard lock(mutex);
		auto endpoint = endpoints.find(target);
		if (endpoint == endpoints.end())
			throw AppError(404, "target project " + target + " has not registered an SA endpoint");
		auto now = core::now_ms();
		std::erase_if(pending, [&](const auto &entry) { return entry.second.expires_at <= now; });
		auto challenge = lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32));
		auto expires = now + 60000;
		pending.emplace(challenge, PeerChallenge{issuer, target, expires});
		return Json{{"saWsUrl", endpoint->second}, {"challenge", challenge}, {"expiresAt", expires}};
	}
	Json verify(const std::string &challenge, const std::string &issuer, const std::string &target) {
		std::lock_guard lock(mutex);
		auto entry = pending.extract(challenge);
		if (entry.empty())
			throw AppError(404, "challenge not found");
		auto &record = entry.mapped();
		if (record.expires_at <= core::now_ms())
			throw AppError(403, "challenge expired");
		if (record.issuer != issuer)
			throw AppError(403, "expected issuer " + record.issuer + ", got " + issuer);
		if (record.target != target)
			throw AppError(403, "expected target " + record.target + ", got " + target);
		return Json{{"valid", true}};
	}
};
std::string required(const Json &p, const char *field) {
	auto it = p.find(field);
	if (it == p.end() || !it->is_string() || *it == "")
		throw AppError(400, std::string("Missing or invalid field: ") + field);
	return it->get<std::string>();
}
} // namespace
void register_managed_relay(ProjectDispatcher &dispatcher) {
	auto peers = std::make_shared<PeerDirectory>();
	dispatcher.add("managed_relay", "register_endpoint", [peers](ProjectCommandContext &ctx, const Json &p) {
		auto url = required(p, "saWsUrl");
		if (!((url.starts_with("ws://") && url.size() > 5) || (url.starts_with("wss://") && url.size() > 6)))
			throw AppError(400, "saWsUrl must be ws://... or wss://...");
		std::lock_guard lock(peers->mutex);
		peers->endpoints[ctx.project_key] = url;
		return Json{{"ok", true}};
	});
	dispatcher.add("managed_relay", "unregister_endpoint", [peers](ProjectCommandContext &ctx, const Json &) {
		std::lock_guard lock(peers->mutex);
		peers->endpoints.erase(ctx.project_key);
		return Json{{"ok", true}};
	});
	dispatcher.add("managed_relay", "request_peer", [peers](ProjectCommandContext &ctx, const Json &p) {
		auto target = required(p, "target");
		return peers->request(ctx, target, required(p, "userId"));
	});
	dispatcher.add("managed_relay", "verify_challenge", [peers](ProjectCommandContext &ctx, const Json &p) {
		auto challenge = required(p, "challenge");
		return peers->verify(challenge, required(p, "claimedIssuer"), ctx.project_key);
	});
}
} // namespace cr::app

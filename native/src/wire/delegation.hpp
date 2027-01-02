// Domain: service-link
// @spec Cr 業務委託
#pragma once

#include <celeritas/operation.hpp>

#include <atomic>
#include <map>
#include <mutex>

#include "app/dispatch.hpp"
#include "core/env.hpp"
#include "app/project_dispatch.hpp"

namespace cr::wire::delegation {

using app::Json;
using Clock = std::chrono::steady_clock;

// Installation policy supplied by the trusted host, never decoded from a request.
// A host may approve only the exact workload and peers named by the policy.
struct Policy {
	std::string sender, sender_key, audience, receiver_key;
	std::string site, runner, provider, model;
	std::int64_t consent_version, budget_micros, max_uses;
	std::string profile, project, contract, data_class, currency, resource;
	// Trusted registration references for the configured Ct service and SPKI.
	std::string actor, sender_id;
	// Each approved scope maps to one trusted, non-privileged operation/version.
	std::map<std::string, std::pair<int,int>> operations;
};

class Authority {
	struct Link;
	struct Grant;
public:
	// Receiver-local handle. Only verified remote Ct credentials can create it.
	class Peer {
		friend class Authority;
		std::shared_ptr<Link> link_;
		explicit Peer(std::shared_ptr<Link> link) : link_(std::move(link)) {}
	public:
		[[nodiscard]] std::string id() const;
		[[nodiscard]] bool live() const;
	};

	Authority(io::Database& db, app::SessionStore& sessions, const app::Config& config, Policy policy);
	~Authority();
	Authority(const Authority&) = delete;
	Authority& operator=(const Authority&) = delete;
	void register_owner_commands(app::Dispatcher& dispatcher);
	Peer authenticate(const celeritas::Credentials& credentials);
	// Only the authenticated inbound service command may reach this adapter.
	Json transport(const Peer& peer, const std::string& action, const std::string& payload);
	bool sender(const std::string& name) const { return policy_.sender == name; }
	void register_project_commands(app::ProjectDispatcher& dispatcher);
	std::string ticket(const Peer& sender, const std::string& grant_id);
	void prepare_resume(const Peer& sender, const std::string& grant_id, const std::string& ticket);
	// For Ct's execute/write hooks only, never a substitute for online consumption.
	celeritas::Caller caller(const Peer& peer, const std::string& grant_id);

private:
	io::Database& db_;
	app::SessionStore& sessions_;
	const app::Config& config_;
	const Policy policy_;
	std::mutex mutex_;
	std::map<std::string, std::shared_ptr<Link>> links_;
	std::map<std::string, std::weak_ptr<std::atomic_bool>> permits_;

	Json facts(io::Database& tx, const std::string& user);
	Json preview(app::CommandContext& ctx, const Json& input);
	Json approve(app::CommandContext& ctx, const Json& input);
	Json inspect(app::CommandContext& ctx, const Json& input);
	Json revoke(app::CommandContext& ctx, const Json& input);
	std::shared_ptr<Link> channel(const std::string& id);
	Grant current(io::Database& tx, const std::string& id, bool reconnect = false);
	void invalidate(const std::string& id);
	Json business(app::ProjectCommandContext& ctx, const std::string& action, const Json& input);
	Json terms(const Json& consent) const;
	struct Pending { std::string connection, digest; Clock::time_point until; };
	std::map<std::string, Pending> pending_;
};

// Absent policy leaves all handlers unregistered. Invalid configuration aborts startup.
std::unique_ptr<Authority> configured(const core::EnvSource& env, io::Database& db,
                                       app::SessionStore& sessions, const app::Config& config);

} // namespace cr::wire::delegation

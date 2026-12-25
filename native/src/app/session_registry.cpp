// Domain: session-lifecycle
// @spec Cernere セキュリティ設計書 / 2. 認証アーキテクチャ / 2.2 常時接続による継続的検証
#include "app/session_registry.hpp"

namespace cr::app {

void SessionRegistry::register_session(const std::string& session_id, const std::string& user_id,
                                       std::shared_ptr<SessionSink> sink) {
	std::lock_guard lock(mu_);
	sessions_[session_id] = Entry{user_id, std::move(sink)};
	user_sessions_[user_id].insert(session_id);
}

void SessionRegistry::unregister(const std::string& session_id) {
	std::lock_guard lock(mu_);
	const auto it = sessions_.find(session_id);
	if (it == sessions_.end()) return;
	const std::string user = it->second.user_id;
	sessions_.erase(it);
	auto us = user_sessions_.find(user);
	if (us != user_sessions_.end()) {
		us->second.erase(session_id);
		if (us->second.empty()) user_sessions_.erase(us);
	}
}

bool SessionRegistry::is_online(const std::string& user_id) const {
	std::lock_guard lock(mu_);
	const auto it = user_sessions_.find(user_id);
	return it != user_sessions_.end() && !it->second.empty();
}

std::vector<std::string> SessionRegistry::online_user_ids() const {
	std::lock_guard lock(mu_);
	std::vector<std::string> out;
	for (const auto& [user, _] : user_sessions_) out.push_back(user);
	return out;
}

std::size_t SessionRegistry::size() const {
	std::lock_guard lock(mu_);
	return sessions_.size();
}

std::vector<std::shared_ptr<SessionSink>> SessionRegistry::sinks_for_user_locked(const std::string& user_id) const {
	std::vector<std::shared_ptr<SessionSink>> out;
	const auto it = user_sessions_.find(user_id);
	if (it == user_sessions_.end()) return out;
	for (const auto& sid : it->second) {
		const auto s = sessions_.find(sid);
		if (s != sessions_.end()) out.push_back(s->second.sink);
	}
	return out;
}

void SessionRegistry::send_to(const std::string& session_id, const Json& message) {
	std::shared_ptr<SessionSink> sink;
	{
		std::lock_guard lock(mu_);
		const auto it = sessions_.find(session_id);
		if (it == sessions_.end()) return;
		sink = it->second.sink;
	}
	sink->deliver(message);
}

void SessionRegistry::send_to_user(const std::string& user_id, const Json& message) {
	std::vector<std::shared_ptr<SessionSink>> sinks;
	{
		std::lock_guard lock(mu_);
		sinks = sinks_for_user_locked(user_id);
	}
	for (auto& s : sinks) s->deliver(message);
}

void SessionRegistry::close_user(const std::string& user_id, const std::string& reason) {
	std::vector<std::shared_ptr<SessionSink>> sinks;
	{
		std::lock_guard lock(mu_);
		sinks = sinks_for_user_locked(user_id);
	}
	for (auto& s : sinks) s->close(1008, reason);
	if (user_closed_) user_closed_(user_id);
}

bool SessionRegistry::relay(const std::string& from_session, const std::string& from_user,
                            const core::ws::RelayTarget& target, const Json& payload, const RelayGroup& group) {
	std::set<std::string> accounts{from_user};
	accounts.insert(group.account_ids.begin(), group.account_ids.end());
	const Json msg = core::ws::relayed_message(from_session, payload);
	std::vector<std::shared_ptr<SessionSink>> targets;
	{
		std::lock_guard lock(mu_);
		const auto collect_group = [&] {
			for (const auto& user : accounts) {
				const auto it = user_sessions_.find(user);
				if (it == user_sessions_.end()) continue;
				for (const auto& sid : it->second) {
					if (sid == from_session) continue;
					const auto s = sessions_.find(sid);
					if (s != sessions_.end()) targets.push_back(s->second.sink);
				}
			}
		};
		using Kind = core::ws::RelayTarget::Kind;
		switch (target.kind) {
		case Kind::broadcast:
			collect_group();
			break;
		case Kind::user:
			if (target.id != group.subject && accounts.count(target.id) == 0) return false;
			collect_group();
			break;
		case Kind::session: {
			const auto s = sessions_.find(target.id);
			if (s == sessions_.end() || accounts.count(s->second.user_id) == 0) return false;
			targets.push_back(s->second.sink);
			break;
		}
		}
	}
	for (auto& t : targets) t->deliver(msg);
	return true;
}

} // namespace cr::app

// Domain: project-definition
// @spec プロジェクト接続レジストリ
#include "app/project_registry.hpp"

#include "core/time.hpp"

namespace cr::app {

void ProjectRegistry::add(const std::string& project_key, const std::string& connection_id, const std::string& client_id,
                          std::int64_t credential_generation, std::function<void()> close) {
	const auto now = core::now_ms();
	std::lock_guard lock(mu_);
	connections_[project_key][connection_id] = Entry{{connection_id, client_id, now, credential_generation}, std::move(close)};
	last_connected_[project_key] = now;
}

void ProjectRegistry::remove(const std::string& project_key, const std::string& connection_id) {
	std::lock_guard lock(mu_);
	const auto it = connections_.find(project_key);
	if (it == connections_.end()) return;
	it->second.erase(connection_id);
	last_disconnected_[project_key] = core::now_ms();
	if (it->second.empty()) connections_.erase(it);
}

void ProjectRegistry::close_before_generation(const std::string& project_key, std::int64_t current_generation) {
	std::vector<std::function<void()>> to_close;
	{
		std::lock_guard lock(mu_);
		const auto it = connections_.find(project_key);
		if (it == connections_.end()) return;
		for (const auto& [id, entry] : it->second) {
			if (entry.info.credential_generation < current_generation) to_close.push_back(entry.close);
		}
	}
	for (const auto& close : to_close) {
		try {
			close();
		} catch (...) {
			// 要求ごとに DB の世代も確かめるので、閉じ損ねても古い世代の要求は通らない。
		}
	}
}

ProjectStatus ProjectRegistry::status_locked(const std::string& project_key) const {
	ProjectStatus s;
	if (const auto it = connections_.find(project_key); it != connections_.end()) s.connection_count = it->second.size();
	if (const auto it = last_connected_.find(project_key); it != last_connected_.end()) s.last_connected_at_ms = it->second;
	if (const auto it = last_disconnected_.find(project_key); it != last_disconnected_.end()) s.last_disconnected_at_ms = it->second;
	return s;
}

ProjectStatus ProjectRegistry::status(const std::string& project_key) const {
	std::lock_guard lock(mu_);
	return status_locked(project_key);
}

std::map<std::string, ProjectStatus> ProjectRegistry::all_status() const {
	std::lock_guard lock(mu_);
	std::map<std::string, ProjectStatus> out;
	for (const auto& [key, _] : connections_) out[key] = status_locked(key);
	for (const auto& [key, _] : last_connected_) out[key] = status_locked(key);
	return out;
}

std::vector<ProjectConnectionInfo> ProjectRegistry::connections(const std::string& project_key) const {
	std::lock_guard lock(mu_);
	std::vector<ProjectConnectionInfo> out;
	if (const auto it = connections_.find(project_key); it != connections_.end()) {
		for (const auto& [id, entry] : it->second) out.push_back(entry.info);
	}
	return out;
}

} // namespace cr::app

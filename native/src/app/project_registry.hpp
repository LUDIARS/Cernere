// Domain: project-definition
// @spec プロジェクト接続レジストリ
#pragma once
// /ws/project の接続の登録簿 (server/src/ws/project-registry.ts)。プロセスの中だけ (複数インスタンスでは各自の接続だけ)。
// 管理画面の「使用中」表示と、資格情報を入れ替えた直後に古い世代の接続を閉じるのに使う。

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace cr::app {

struct ProjectStatus {
	std::size_t connection_count = 0;
	std::optional<std::int64_t> last_connected_at_ms;
	std::optional<std::int64_t> last_disconnected_at_ms;
};

struct ProjectConnectionInfo {
	std::string connection_id;
	std::string client_id;
	std::int64_t connected_at_ms = 0;
	std::int64_t credential_generation = 0;
};

// Thread-safety: thread-safe。close は lock の外で呼ぶので、その中から登録簿を呼んでよい。
class ProjectRegistry {
public:
	void add(const std::string& project_key, const std::string& connection_id, const std::string& client_id,
	         std::int64_t credential_generation, std::function<void()> close);
	void remove(const std::string& project_key, const std::string& connection_id);
	/** closeConnectionsBeforeGeneration: このプロセスの旧世代の接続を閉じる (close は登録簿の lock の外で呼ぶ)。 */
	void close_before_generation(const std::string& project_key, std::int64_t current_generation);
	[[nodiscard]] ProjectStatus status(const std::string& project_key) const;
	/** 一度でも繋がったことのある全 project の状態。 */
	[[nodiscard]] std::map<std::string, ProjectStatus> all_status() const;
	[[nodiscard]] std::vector<ProjectConnectionInfo> connections(const std::string& project_key) const;

private:
	struct Entry {
		ProjectConnectionInfo info;
		std::function<void()> close;
	};
	ProjectStatus status_locked(const std::string& project_key) const;

	mutable std::mutex mu_;
	std::map<std::string, std::map<std::string, Entry>> connections_;
	std::map<std::string, std::int64_t> last_connected_;
	std::map<std::string, std::int64_t> last_disconnected_;
};

} // namespace cr::app

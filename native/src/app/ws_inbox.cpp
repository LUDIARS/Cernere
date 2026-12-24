// Domain: websocket-transport
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 3. 外から届く受け口の一覧 (移植の単位) / 3.2 WS
#include "app/ws_inbox.hpp"

#include <utility>

namespace cr::app {

WsInbox::Push WsInbox::push(std::function<void()> task, bool counts) {
	std::lock_guard lock(mu_);
	if (counts) {
		if (overflowed_ || pending_ >= max_pending_) {
			overflowed_ = true;
			return Push::rejected;
		}
		++pending_;
	}
	tasks_.push_back({std::move(task), counts});
	if (draining_) return Push::queued;
	draining_ = true;
	return Push::start_drain;
}

std::optional<std::function<void()>> WsInbox::take() {
	std::lock_guard lock(mu_);
	if (tasks_.empty()) {
		draining_ = false;
		return std::nullopt;
	}
	Task task = std::move(tasks_.front());
	tasks_.pop_front();
	if (task.counts) --pending_;
	return std::move(task.fn);
}

} // namespace cr::app

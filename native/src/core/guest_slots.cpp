// Domain: websocket-transport
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 4. 安全の対応表 (既存の防御 → C++)
#include "core/guest_slots.hpp"

namespace cr::core {

bool GuestSlots::acquire(const std::string& source) {
	std::lock_guard lock(mu_);
	auto it = by_source_.find(source);
	const std::size_t current = it == by_source_.end() ? 0 : it->second;
	if (count_ >= limits_.total || current >= limits_.per_source) return false;
	by_source_[source] = current + 1;
	++count_;
	return true;
}

void GuestSlots::release(const std::string& source) {
	std::lock_guard lock(mu_);
	auto it = by_source_.find(source);
	if (it == by_source_.end() || it->second == 0) return;
	if (--it->second == 0) by_source_.erase(it);
	--count_;
}

std::size_t GuestSlots::size() const {
	std::lock_guard lock(mu_);
	return count_;
}

} // namespace cr::core

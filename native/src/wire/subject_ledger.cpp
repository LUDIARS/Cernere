// Domain: service-link
// @spec サービス間の接続の API / 利用者の証明
#include "wire/subject_ledger.hpp"

#include <utility>

#include "lapilli/crypto.hpp"
#include "lapilli/json.hpp"

namespace cr::wire {

std::string subject_login_id(const app::service::SessionLogin& login, std::string_view audience) {
	// grant は推測できない乱数なので、ほかのサービスが受け取った id と突き合わせることはできない。
	const auto source = lapilli::json::stringify(app::Json::array({"subject-login", login.grant, login.binding, audience}));
	return lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(source));
}

SubjectLoginPtr SubjectLedger::keep(SubjectLogin login) {
	auto& slot = logins_[login.caller][login.id];
	if (!slot) slot = std::make_shared<SubjectLogin>(std::move(login));
	return slot;
}

SubjectLoginPtr SubjectLedger::find(std::string_view caller, std::string_view id) const {
	const auto service = logins_.find(caller);
	if (service == logins_.end()) return nullptr;
	const auto found = service->second.find(id);
	return found == service->second.end() ? nullptr : found->second;
}

void SubjectLedger::end_login(std::string_view caller, std::string_view binding) {
	const auto service = logins_.find(caller);
	if (service == logins_.end()) return;
	for (const auto& [id, login] : service->second) login->revoked |= login->login.binding == binding;
}

void SubjectLedger::prune(std::int64_t now_ms, std::int64_t proof_ms) {
	for (auto& [caller, logins] : logins_) {
		// 控えのほかにだれも持っていなければ、見張られていない。
		std::erase_if(logins, [&](const auto& entry) { return entry.second.use_count() == 1 && entry.second->login.expires + proof_ms < now_ms; });
	}
	std::erase_if(logins_, [](const auto& entry) { return entry.second.empty(); });
}

std::optional<std::int64_t> SubjectLedger::watch(const std::string& service, const SubjectLoginPtr& login) {
	auto& watcher = watchers_[service];
	auto found = watcher.watches.find(login->id);
	if (found == watcher.watches.end()) {
		if (watcher.watches.size() + watcher.revoked.size() >= limit_) return std::nullopt;
		found = watcher.watches.emplace(login->id, Watch{login}).first;
	}
	found->second.number = ++watcher.last_number;
	return found->second.number;
}

void SubjectLedger::release(std::string_view service, const std::set<std::int64_t>& numbers) {
	const auto found = watchers_.find(service);
	if (found == watchers_.end() || numbers.empty()) return;
	std::erase_if(found->second.watches, [&](const auto& entry) { return numbers.contains(entry.second.number); });
}

std::optional<Revocations> SubjectLedger::read(const std::string& service, std::int64_t after) {
	auto& watcher = watchers_[service];
	const auto last = watcher.acknowledged + static_cast<std::int64_t>(watcher.revoked.size());
	if (after > last || after < watcher.acknowledged) return std::nullopt;
	watcher.revoked.erase(watcher.revoked.begin(), watcher.revoked.begin() + (after - watcher.acknowledged));
	watcher.acknowledged = after;
	return Revocations{last, {watcher.revoked.begin(), watcher.revoked.end()}};
}

bool SubjectLedger::watching(std::string_view service) const {
	const auto found = watchers_.find(service);
	return found != watchers_.end() && !found->second.watches.empty();
}

void SubjectLedger::end_service(std::string_view service) {
	if (const auto found = watchers_.find(service); found != watchers_.end()) watchers_.erase(found);
	const auto found = logins_.find(service);
	if (found == logins_.end()) return;
	for (const auto& [id, login] : found->second) login->revoked = true;
	logins_.erase(found);
}

void SubjectLedger::settle() {
	for (auto& [service, watcher] : watchers_) {
		std::erase_if(watcher.watches, [&](const auto& entry) {
			if (!entry.second.login->revoked) return false;
			watcher.revoked.push_back(entry.first);
			return true;
		});
	}
}

std::vector<SubjectLoginPtr> SubjectLedger::watched() const {
	std::vector<SubjectLoginPtr> out; // ログインの相手は 1 つなので、見張るサービスも 1 つ
	for (const auto& [service, watcher] : watchers_) {
		for (const auto& [id, watch] : watcher.watches) {
			if (!watch.login->revoked) out.push_back(watch.login);
		}
	}
	return out;
}

} // namespace cr::wire

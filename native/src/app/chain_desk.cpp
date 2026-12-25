// Domain: process-chain
// @spec チェーンの運び / 受付
#include "app/chain_desk.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

#include "core/log.hpp"
#include "core/time.hpp"

namespace cr::app::chain {

namespace {

using portus::ChainChange;
using portus::ChainTree;

portus::UnitEffect effect_of(core::StepEffect effect) {
	switch (effect) {
	case core::StepEffect::none: return portus::UnitEffect::none;
	case core::StepEffect::committed: return portus::UnitEffect::committed;
	case core::StepEffect::partial: return portus::UnitEffect::partial;
	case core::StepEffect::unknown: break;
	}
	return portus::UnitEffect::unknown;
}

/** 根の下のどれかの段が失敗しているか (根の失敗の理由を、段から伝えるか)。 */
bool has_failed_step(const ChainTree& tree) {
	const auto trace = tree.envelope().trace;
	return std::any_of(trace.begin(), trace.end(), [&tree](const portus::ChainUnit& row) {
		return row.unit != tree.call() && row.status == portus::UnitStatus::failed;
	});
}

} // namespace

portus::Json to_chain_value(const Json& value) { return portus::Json::parse(lapilli::json::stringify(value)); }

/** 木の段を動かす Steps。durable なら、段の始まりを保存してから外に触れさせる。 */
class Desk::TreeSteps final : public core::Steps {
public:
	TreeSteps(Desk& desk, const portus::ChainKey& key) : desk_(desk), key_(key) {}

	[[nodiscard]] std::string root() const override { return key_.call; }
	std::string add(const std::string& parent, const core::StepPlan& plan) override {
		std::string unit;
		const auto change = desk_.change(key_, [&](ChainTree& tree, std::int64_t now) {
			portus::UnitSpec spec;
			spec.name = plan.name;
			spec.key = plan.key;
			spec.after = plan.after;
			spec.required = plan.required;
			auto added = tree.add(parent, spec, now);
			unit = std::move(added.unit);
			return added.change;
		});
		if (change == ChainChange::invalid) throw std::logic_error("invalid chain step: " + plan.name);
		if (change != ChainChange::ok) throw core::StepStopped();
		return unit;
	}
	void begin(const std::string& step) override {
		if (desk_.closing() || desk_.change(key_, [&](ChainTree& tree, std::int64_t now) { return tree.start(step, now); }) != ChainChange::ok) throw core::StepStopped();
		if (desk_.wait_saved(key_)) return;
		failed(step, {"storage-unavailable", true, core::StepEffect::none});
		throw core::StepStopped();
	}
	// 終わりの知らせは、期限で先に閉じた木には入らない。それで正しいので、結果は見ない。
	void done(const std::string& step, const std::optional<Json>& result, core::StepEffect effect) override {
		desk_.change(key_, [&](ChainTree& tree, std::int64_t now) {
			if (result && tree.set_result(step, to_chain_value(*result)) == ChainChange::invalid) throw std::logic_error("invalid chain step result");
			return tree.finish(step, now, effect_of(effect));
		});
	}
	void failed(const std::string& step, const core::StepFailure& failure) override {
		desk_.change(key_, [&](ChainTree& tree, std::int64_t now) {
			return tree.fail(step, portus::ChainProblem{failure.kind, failure.retryable, std::nullopt}, effect_of(failure.effect), now);
		});
	}
	void stopped(const std::string& step, core::StepEffect effect) override {
		if (desk_.closing()) return; // 途中のまま残し、次の起動で interrupted にする
		desk_.change(key_, [&](ChainTree& tree, std::int64_t now) { return tree.confirm_cancelled(step, effect_of(effect), now); });
	}
	[[nodiscard]] bool stopping() const override {
		const std::lock_guard lock(desk_.mutex_);
		const auto* tree = desk_.host_.tree(key_);
		return desk_.closed_ || tree == nullptr || tree->finished() || tree->cancel_requested() || tree->revoked();
	}

private:
	Desk& desk_;
	const portus::ChainKey& key_;
};

Desk::Desk(Options options)
    : options_(std::move(options)), host_(options_.host), open_(options_.store == nullptr), keeper_([this](const std::stop_token& stop) { keep(stop); }), timer_([this](const std::stop_token& stop) { watch(stop); }) {}

std::uint64_t Desk::connect(Sink sink) {
	const std::lock_guard lock(mutex_);
	sinks_.emplace(++last_connection_, std::move(sink));
	return last_connection_;
}

void Desk::disconnect(std::uint64_t connection) {
	const std::lock_guard lock(mutex_);
	host_.drop_connection(connection);
	sinks_.erase(connection);
	asked_.erase(connection);
}

bool Desk::closing() {
	const std::lock_guard lock(mutex_);
	return closed_;
}

bool Desk::stores() {
	const std::lock_guard lock(mutex_);
	return storing_ && !closed_;
}

bool Desk::serving() {
	const std::lock_guard lock(mutex_);
	return open_ && !closed_;
}

void Desk::open() {
	const std::lock_guard lock(mutex_);
	open_ = !lost_;
}

void Desk::lose() {
	const std::lock_guard lock(mutex_);
	drop_records();
}

void Desk::drop_records() {
	if (std::exchange(lost_, true)) return;
	core::log::error("[chain] the record store is no longer held by this process; chains are refused until the server restarts");
	open_ = false;
	closed_ = true;
	to_save_.clear();
	to_forget_.clear();
	refuse_asked(nullptr);
	saved_.notify_all();
}

void Desk::close() {
	const std::lock_guard lock(mutex_);
	closed_ = true;
	saved_.notify_all();
}

void Desk::restore(const std::function<const portus::ChainOperation*(std::uint16_t operation, std::uint16_t version)>& find) {
	if (options_.store == nullptr) return;
	const auto records = options_.store->load();
	const std::lock_guard lock(mutex_);
	portus::ChainHostOutput out;
	for (const auto& record : records) {
		const auto* operation = find(record.operation, record.contract_version);
		if (operation == nullptr || !host_.restore(record, *operation, core::now_ms(), out)) {
			core::log::warn("[chain] a stored record belongs to no known operation (" + std::to_string(record.operation) + ")");
			continue;
		}
		durable_[record.key].saved_seq = record.envelope.seq;
	}
	open_ = storing_ = !lost_;
	settle(out);
}

portus::ChainAdmission Desk::accept(const portus::ChainPeer& peer, const portus::ChainOperation& operation, const portus::ChainContext& context,
                                    const std::string& digest, const portus::ChainDestination& from, const std::string& alone) {
	const auto refuse = [](portus::ChainError error) { return portus::ChainAdmission{portus::ChainAdmission::Kind::refused, error}; };
	const portus::ChainKey key{peer.service, context.chain, context.call};
	const std::lock_guard lock(mutex_);
	if (!open_ || closed_ || (operation.durable && !storing_)) return refuse(portus::ChainError::unavailable);
	const bool known = host_.tree(key) != nullptr;
	const bool busy = !alone.empty() && std::any_of(alone_.begin(), alone_.end(), [&alone](const auto& running) { return running.second == alone; });
	if (!known && busy) return refuse(portus::ChainError::busy);
	portus::ChainHostOutput out;
	const auto admission = host_.accept(peer, operation, context, digest, from, core::now_ms(), out);
	if (admission.kind == portus::ChainAdmission::Kind::started) {
		if (!alone.empty()) alone_[key] = alone;
		if (operation.durable) durable_[key];
	}
	if (admission.kind != portus::ChainAdmission::Kind::refused) ask(from, key);
	settle(out);
	return admission;
}

std::optional<portus::ChainAdmission> Desk::resume(const portus::ChainPeer& peer, const portus::ChainOperation& operation, const portus::ChainContext& context,
                                                   const std::string& digest, const portus::ChainDestination& from) {
	{
		const std::lock_guard lock(mutex_);
		if (!open_) return portus::ChainAdmission{portus::ChainAdmission::Kind::refused, portus::ChainError::unavailable};
		if (host_.tree({peer.service, context.chain, context.call}) == nullptr) return std::nullopt;
	}
	return accept(peer, operation, context, digest, from);
}

std::optional<portus::ChainError> Desk::read(const portus::ChainPeer& peer, const portus::ReadChainRequest& request, const portus::ChainDestination& from) {
	const std::lock_guard lock(mutex_);
	if (!open_) return portus::ChainError::unavailable;
	portus::ChainHostOutput out;
	const auto error = host_.read(peer, request, from, core::now_ms(), out);
	if (!error) ask(from, {peer.service, request.chain, request.call});
	settle(out);
	return error;
}

void Desk::revoke(const std::string& subject) {
	const std::lock_guard lock(mutex_);
	portus::ChainHostOutput out;
	host_.revoke_subject(subject, core::now_ms(), out);
	settle(out);
}

void Desk::ask(const portus::ChainDestination& from, const portus::ChainKey& key) {
	if (const auto sink = sinks_.find(from.connection); sink != sinks_.end() && sink->second.once) asked_[from.connection] = {key, from};
}

portus::ChainHost::CancelResult Desk::cancel(const portus::ChainPeer& peer, const portus::CancelChainRequest& request) {
	const std::lock_guard lock(mutex_);
	if (!open_) return {portus::ChainError::unavailable, {}};
	portus::ChainHostOutput out;
	auto result = host_.cancel(peer, request, core::now_ms(), out);
	settle(out);
	return result;
}

std::optional<portus::ChainState> Desk::state(const portus::ChainKey& key) {
	const std::lock_guard lock(mutex_);
	const auto* tree = host_.tree(key);
	return tree == nullptr ? std::nullopt : std::optional(tree->state());
}

void Desk::perform(const portus::ChainKey& key, const Work& work, const Explain& explain) {
	struct Leave { // 仕事が本当に終わってから、同じ名前の次の仕事を通す
		Desk& desk;
		const portus::ChainKey& key;
		~Leave() {
			const std::lock_guard lock(desk.mutex_);
			desk.alone_.erase(key);
		}
	};
	const Leave leave{*this, key};
	TreeSteps steps(*this, key);
	try {
		steps.begin(steps.root());
		const auto data = to_chain_value(work(steps));
		change(key, [&](ChainTree& tree, std::int64_t now) {
			if (tree.set_data(data, now) == ChainChange::too_large) return tree.fail(key.call, portus::ChainProblem{"result-too-large", false, std::nullopt}, portus::UnitEffect::unknown, now);
			return tree.finish(key.call, now);
		});
	} catch (const core::StepStopped&) {
		steps.stopped(steps.root(), core::StepEffect::none);
		throw;
	} catch (const std::exception& error) {
		const auto failure = explain(error);
		change(key, [&](ChainTree& tree, std::int64_t now) {
			// 段の失敗は、段から根へ伝わる。段の外で失敗したときだけ、根に理由を書く。
			if (has_failed_step(tree)) return tree.finish(key.call, now);
			if (tree.cancel_requested() || tree.revoked()) return tree.confirm_cancelled(key.call, portus::UnitEffect::none, now);
			return tree.fail(key.call, portus::ChainProblem{failure.kind, failure.retryable, std::nullopt}, effect_of(failure.effect), now);
		});
		throw;
	}
}

ChainChange Desk::change(const portus::ChainKey& key, const std::function<ChainChange(ChainTree&, std::int64_t now)>& edit) {
	const std::lock_guard lock(mutex_);
	auto* tree = host_.tree(key);
	if (tree == nullptr) return ChainChange::no_unit;
	const auto now = core::now_ms();
	const auto result = edit(*tree, now);
	portus::ChainHostOutput out;
	host_.flush(key, now, out);
	settle(out);
	return result;
}

void Desk::settle(const portus::ChainHostOutput& out) {
	if (lost_) return;
	for (const auto& frame : out.frames) {
		const auto sink = sinks_.find(frame.to.connection);
		if (sink == sinks_.end()) continue;
		sink->second.send(frame);
		if (!sink->second.once) continue;
		sinks_.erase(sink);
		asked_.erase(frame.to.connection);
	}
	for (const auto& to : out.released) {
		if (const auto sink = sinks_.find(to.connection); sink != sinks_.end() && sink->second.released) sink->second.released(to.request_id);
	}
	for (const auto& key : out.check) {
		auto* tree = host_.tree(key);
		if (tree != nullptr && !tree->take_stops().empty() && options_.on_stop) options_.on_stop(key);
	}
	to_save_.insert(out.save.begin(), out.save.end());
	to_forget_.insert(out.forget.begin(), out.forget.end());
	if (!to_save_.empty() || !to_forget_.empty()) work_.notify_one();
	due_.notify_one();
}

void Desk::keep(const std::stop_token& stop) {
	std::unique_lock lock(mutex_);
	while (true) {
		// 止められても、残っている分は書き終える。
		work_.wait(lock, stop, [this] { return !to_save_.empty() || !to_forget_.empty(); });
		if (to_save_.empty() && to_forget_.empty()) return;
		if (!to_forget_.empty()) {
			const auto key = *to_forget_.begin();
			to_forget_.erase(to_forget_.begin());
			durable_.erase(key);
			lock.unlock();
			try {
				options_.store->forget(key);
			} catch (const std::exception&) {
				core::log::warn("[chain] an old record could not be deleted"); // 次の起動が、古い記録として消す
			}
			lock.lock();
			continue;
		}
		const auto key = *to_save_.begin();
		to_save_.erase(to_save_.begin());
		if (save_one(lock, key)) continue;
		if (lost_) continue;
		if (stop.stop_requested()) return;
		give_up_unsaved(key);
		constexpr auto retry_after = std::chrono::seconds(1);
		saved_.wait_for(lock, stop, retry_after, [] { return false; });
		if (!lost_) to_save_.insert(key);
	}
}

bool Desk::save_one(std::unique_lock<std::mutex>& lock, const portus::ChainKey& key) {
	const auto record = host_.record(key);
	if (!record) return true;
	lock.unlock();
	bool written = false, held = true;
	try {
		options_.store->save(*record);
		written = true;
	} catch (const std::exception&) {
		core::log::error("[chain] a record could not be saved");
		held = options_.store->held();
	}
	lock.lock();
	if (!held) drop_records();
	if (!written) return false;
	durable_[key].saved_seq = record->envelope.seq;
	portus::ChainHostOutput out;
	host_.saved(key, record->envelope.seq, core::now_ms(), out);
	settle(out);
	saved_.notify_all();
	return true;
}

bool Desk::wait_saved(const portus::ChainKey& key) {
	std::unique_lock lock(mutex_);
	const auto* tree = host_.tree(key);
	const auto found = durable_.find(key);
	if (tree == nullptr || found == durable_.end()) return true; // durable でない
	const auto& saving = found->second;
	const auto needed = tree->seq();
	saved_.wait_for(lock, options_.save_wait, [&] { return saving.saved_seq >= needed || saving.refused || closed_; });
	return saving.saved_seq >= needed && !saving.refused;
}

void Desk::give_up_unsaved(const portus::ChainKey& key) {
	const auto found = durable_.find(key);
	if (found == durable_.end() || found->second.saved_seq > 0) return;
	found->second.refused = true;
	saved_.notify_all();
	refuse_asked(&key);
}

void Desk::refuse_asked(const portus::ChainKey* key) {
	for (auto asked = asked_.begin(); asked != asked_.end();) {
		if (key != nullptr && asked->second.key != *key) {
			++asked;
			continue;
		}
		const auto to = asked->second.to;
		asked = asked_.erase(asked);
		sinks_.at(to.connection).send({to, portus::ServiceFrameKind::error, {}, portus::ChainError::unavailable});
		sinks_.erase(to.connection);
		host_.drop_connection(to.connection);
	}
}

void Desk::watch(const std::stop_token& stop) {
	std::unique_lock lock(mutex_);
	while (!stop.stop_requested()) {
		const auto due = host_.next_due();
		if (!due) {
			due_.wait(lock, stop, [this] { return host_.next_due().has_value(); });
			continue;
		}
		const auto left = *due - core::now_ms();
		if (left > 0) {
			// 早い予定が入ったら起きて、待つ時間を決め直す。
			due_.wait_for(lock, stop, std::chrono::milliseconds(left), [this, due] { return host_.next_due() != due; });
			continue;
		}
		portus::ChainHostOutput out;
		host_.poll(core::now_ms(), out);
		settle(out);
	}
}

} // namespace cr::app::chain

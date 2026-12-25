// Domain: process-chain
// @spec チェーンの運び / 受付
#include "app/chain_desk.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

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

/** 木の段を動かす Steps。 */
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
		if (desk_.change(key_, [&](ChainTree& tree, std::int64_t now) { return tree.start(step, now); }) != ChainChange::ok) throw core::StepStopped();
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
		desk_.change(key_, [&](ChainTree& tree, std::int64_t now) { return tree.confirm_cancelled(step, effect_of(effect), now); });
	}
	[[nodiscard]] bool stopping() const override {
		const std::lock_guard lock(desk_.mutex_);
		const auto* tree = desk_.host_.tree(key_);
		return tree == nullptr || tree->finished() || tree->cancel_requested() || tree->revoked();
	}

private:
	Desk& desk_;
	const portus::ChainKey& key_;
};

Desk::Desk(Options options)
    : options_(std::move(options)), host_(options_.host), timer_([this](const std::stop_token& stop) { watch(stop); }) {}

std::uint64_t Desk::connect(Sink sink) {
	const std::lock_guard lock(mutex_);
	sinks_.emplace(++last_connection_, std::move(sink));
	return last_connection_;
}

void Desk::disconnect(std::uint64_t connection) {
	const std::lock_guard lock(mutex_);
	host_.drop_connection(connection);
	sinks_.erase(connection);
}

portus::ChainAdmission Desk::accept(const portus::ChainPeer& peer, const portus::ChainOperation& operation, const portus::ChainContext& context,
                                    std::string digest, const portus::ChainDestination& from) {
	const std::lock_guard lock(mutex_);
	portus::ChainHostOutput out;
	const auto admission = host_.accept(peer, operation, context, std::move(digest), from, core::now_ms(), out);
	settle(out);
	return admission;
}

portus::ChainHost::CancelResult Desk::cancel(const portus::ChainPeer& peer, const portus::CancelChainRequest& request) {
	const std::lock_guard lock(mutex_);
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

/** 台帳が出したものを処理する (lock の中)。 */
void Desk::settle(const portus::ChainHostOutput& out) {
	for (const auto& frame : out.frames) {
		if (const auto sink = sinks_.find(frame.to.connection); sink != sinks_.end()) sink->second(frame);
	}
	for (const auto& key : out.check) {
		auto* tree = host_.tree(key);
		if (tree != nullptr && !tree->take_stops().empty() && options_.on_stop) options_.on_stop(key);
	}
	due_.notify_one();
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

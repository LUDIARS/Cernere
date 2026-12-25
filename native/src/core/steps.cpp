// Domain: process-chain
// @spec チェーンの運び / 段
#include "core/steps.hpp"

namespace cr::core {

namespace {

class Silent final : public Steps {
public:
	[[nodiscard]] std::string root() const override { return {}; }
	std::string add(const std::string& /*parent*/, const StepPlan& /*plan*/) override { return {}; }
	void begin(const std::string& /*step*/) override {}
	void done(const std::string& /*step*/, const std::optional<lapilli::json::Json>& /*result*/, StepEffect /*effect*/) override {}
	void failed(const std::string& /*step*/, const StepFailure& /*failure*/) override {}
	void stopped(const std::string& /*step*/, StepEffect /*effect*/) override {}
	[[nodiscard]] bool stopping() const override { return false; }
};

} // namespace

Steps& silent_steps() {
	static Silent silent;
	return silent;
}

StepSequence::StepSequence(Steps& steps, const std::string& parent, const std::vector<std::string>& names) : steps_(steps), names_(names) {
	for (const auto& name : names) units_.push_back(steps.add(parent, StepPlan{name, units_.empty() ? std::string() : units_.back()}));
}

void StepSequence::next(const std::optional<lapilli::json::Json>& result, StepEffect effect) {
	finish(result, effect);
	steps_.begin(units_.at(at_));
	++at_;
	open_ = true;
}

void StepSequence::finish(const std::optional<lapilli::json::Json>& result, StepEffect effect) {
	if (!open_) return;
	open_ = false;
	steps_.done(unit(), result, effect);
}

void StepSequence::fail(const StepFailure& failure) {
	if (!open_) return;
	open_ = false;
	steps_.failed(unit(), failure);
}

void StepSequence::stop(StepEffect effect) {
	if (!open_) return;
	open_ = false;
	steps_.stopped(unit(), effect);
}

} // namespace cr::core

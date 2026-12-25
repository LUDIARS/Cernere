// Domain: process-chain
#pragma once
// 段の知らせをそのまま書き留める Steps。"<名前>[<key>] <状態>[ <結果か理由>]" を起きた順に並べる。

#include <map>
#include <string>
#include <vector>

#include "core/steps.hpp"

namespace cr::test {

class RecordedSteps final : public core::Steps {
public:
	std::vector<std::string> events;
	std::string stop_at; // この段を始めようとしたら、止められたことにする
	bool stop_requested = false;

	[[nodiscard]] std::string root() const override { return "1"; }
	std::string add(const std::string& parent, const core::StepPlan& plan) override {
		auto unit = parent + "." + std::to_string(++children_[parent]);
		names_[unit] = plan.name + (plan.key.empty() ? "" : "[" + plan.key + "]");
		return unit;
	}
	void begin(const std::string& step) override {
		if (!stop_at.empty() && names_.at(step) == stop_at) stop_requested = true;
		if (stop_requested) throw core::StepStopped();
		events.push_back(names_.at(step) + " begin");
	}
	void done(const std::string& step, const std::optional<lapilli::json::Json>& result, core::StepEffect /*effect*/) override {
		events.push_back(names_.at(step) + " done" + (result ? " " + lapilli::json::stringify(*result) : ""));
	}
	void failed(const std::string& step, const core::StepFailure& failure) override { events.push_back(names_.at(step) + " failed " + failure.kind); }
	void stopped(const std::string& step, core::StepEffect /*effect*/) override { events.push_back(names_.at(step) + " stopped"); }
	[[nodiscard]] bool stopping() const override { return stop_requested; }

	/** 最後の出来事。無ければ空。 */
	[[nodiscard]] std::string last() const { return events.empty() ? std::string() : events.back(); }

private:
	std::map<std::string, int> children_;
	std::map<std::string, std::string> names_;
};

} // namespace cr::test

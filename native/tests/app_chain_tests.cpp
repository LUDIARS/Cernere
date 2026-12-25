// Domain: process-chain
// 子プロセスの形 (標準入力の一行で始め、段の様子を一行ずつ返す) と、段の受付。

#include <array>
#include <atomic>
#include <chrono>
#include <latch>
#include <mutex>
#include <thread>

#include <unistd.h>

#include "app/chain_desk.hpp"
#include "app/chain_lines.hpp"
#include "lapilli/test/check.hpp"
#include "portus/chain_json.hpp"

using namespace cr;
using app::chain::LineCommand;
using lapilli::json::Json;

namespace {

const std::string chain_id = "3f0e1c52-7b1d-4a55-9c1e-2a7f0a6d9b10";

Json start_line(Json fields, const Json& extra = Json::object()) {
	Json ctx{{"chain", chain_id}, {"call", "1"}, {"unitLimit", 256}};
	ctx.update(extra);
	fields["ctx"] = std::move(ctx);
	return fields;
}

/** 標準入力の代わりの管。 */
class Pipe {
public:
	Pipe() { LAPILLI_CHECK_EQ(::pipe(ends_.data()), 0); }
	Pipe(const Pipe&) = delete;
	Pipe& operator=(const Pipe&) = delete;
	~Pipe() {
		::close(ends_[0]);
		close_writer();
	}
	void write(const std::string& text) const { LAPILLI_CHECK_EQ(::write(ends_[1], text.data(), text.size()), static_cast<ssize_t>(text.size())); }
	void write(const Json& line) const { write(lapilli::json::stringify(line) + "\n"); }
	void close_writer() {
		if (ends_[1] >= 0) ::close(ends_[1]);
		ends_[1] = -1;
	}
	[[nodiscard]] int reader() const { return ends_[0]; }

private:
	std::array<int, 2> ends_{-1, -1};
};

struct Run {
	int code = -1;
	std::vector<portus::ChainLine> lines;
	[[nodiscard]] const portus::ChainEnvelope& last() const { return *lines.back().envelope; }
	/** 最後の封筒に出た "<名前> <状態>" (前の封筒の分も含めて、新しいもの)。 */
	[[nodiscard]] std::map<std::string, std::string> steps() const {
		std::map<std::string, std::string> out;
		for (const auto& line : lines) {
			if (!line.envelope) continue;
			for (const auto& row : line.envelope->trace) out[row.name] = std::string(portus::to_string(row.status)) + (row.error ? " " + row.error->kind : "");
		}
		return out;
	}
};

LineCommand command_of(std::function<Json(core::Steps&)> work) {
	LineCommand command;
	command.name = "sample-run";
	command.timeout_ms = 60'000;
	command.prepare = [work = std::move(work)](const Json&) { return work; };
	command.explain = [](const std::exception&) { return core::StepFailure{"internal", false, core::StepEffect::unknown}; };
	return command;
}

Run run(const LineCommand& command, const Pipe& input) {
	Run out;
	out.code = app::chain::run_lines(command, input.reader(), [&out](const std::string& text) {
		LAPILLI_CHECK(text.ends_with('\n') && text.find('\n') == text.size() - 1);
		const auto line = portus::parse_chain_line(text.substr(0, text.size() - 1));
		LAPILLI_CHECK(line.value.has_value());
		out.lines.push_back(*line.value);
	});
	return out;
}

} // namespace

LAPILLI_TEST("すぐ終わる仕事は、段の結果と data を 1 行で返す") {
	Pipe input;
	input.write(start_line(Json{{"name", "a"}}));
	Json seen;
	auto command = command_of([](core::Steps& steps) {
		core::StepSequence stages(steps, steps.root(), {"first", "second"});
		stages.next();
		stages.next(Json{{"count", 2}});
		stages.finish(std::nullopt, core::StepEffect::committed);
		return Json{{"ok", true}};
	});
	const auto work = command.prepare;
	command.prepare = [&](const Json& fields) {
		seen = fields;
		return work(fields);
	};
	const auto done = run(command, input);
	LAPILLI_CHECK_EQ(done.code, 0);
	LAPILLI_CHECK_EQ(done.lines.size(), std::size_t{1});
	LAPILLI_CHECK(done.lines[0].kind == portus::ChainLine::Kind::response && done.last().state == portus::ChainState::succeeded);
	LAPILLI_CHECK_EQ(done.last().data->dump(), std::string(R"({"ok":true})"));
	LAPILLI_CHECK_EQ(done.steps(), (std::map<std::string, std::string>{{"sample-run", "succeeded"}, {"first", "succeeded"}, {"second", "succeeded"}}));
	LAPILLI_CHECK_EQ(seen, (Json{{"name", "a"}})); // ctx は仕事に渡さない
}

LAPILLI_TEST("規定時間を超えたら途中の様子を返し、続きを知らせる") {
	Pipe input;
	input.write(start_line(Json::object(), Json{{"waitMs", 1}}));
	const auto done = run(command_of([](core::Steps& steps) {
		core::StepSequence stages(steps, steps.root(), {"slow"});
		stages.next();
		std::this_thread::sleep_for(std::chrono::milliseconds(80));
		stages.finish();
		return Json::object();
	}), input);
	LAPILLI_CHECK_EQ(done.code, 0);
	LAPILLI_CHECK(done.lines.size() >= 2 && done.lines[0].kind == portus::ChainLine::Kind::response);
	LAPILLI_CHECK(done.lines[0].envelope->state == portus::ChainState::pending);
	LAPILLI_CHECK(done.lines.back().kind == portus::ChainLine::Kind::push && done.last().state == portus::ChainState::succeeded);
}

LAPILLI_TEST("段の失敗は、その段の理由で根に伝わる。段の外の失敗は、根に理由を書く") {
	Pipe input;
	input.write(start_line(Json::object()));
	std::string reported;
	auto command = command_of([](core::Steps& steps) -> Json {
		core::StepSequence stages(steps, steps.root(), {"first", "second"});
		stages.next();
		stages.fail({"disk-full", true});
		throw std::runtime_error("full");
	});
	command.report = [&reported](const std::exception& error) { reported = error.what(); };
	const auto failed = run(command, input);
	LAPILLI_CHECK_EQ(failed.code, 1);
	LAPILLI_CHECK_EQ(reported, std::string("full"));
	LAPILLI_CHECK_EQ(failed.steps(), (std::map<std::string, std::string>{{"sample-run", "failed child-failed"}, {"first", "failed disk-full"}, {"second", "skipped"}}));

	Pipe again;
	again.write(start_line(Json::object()));
	const auto outside = run(command_of([](core::Steps&) -> Json { throw std::runtime_error("no steps yet"); }), again);
	LAPILLI_CHECK_EQ(outside.code, 1);
	LAPILLI_CHECK_EQ(outside.steps(), (std::map<std::string, std::string>{{"sample-run", "failed internal"}}));
}

LAPILLI_TEST("取り消すと、動いている仕事に知らせて、止まってから終わる") {
	Pipe input;
	input.write(start_line(Json::object(), Json{{"waitMs", 1}}));
	std::atomic<bool> told = false;
	auto command = command_of([&](core::Steps& steps) -> Json {
		core::StepSequence stages(steps, steps.root(), {"long", "after"});
		stages.next();
		input.write(Json{{"type", "other"}});
		input.write(Json{{"type", "cancel"}, {"cancelId", "c1"}, {"reason", "user"}});
		while (!steps.stopping()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
		stages.stop(core::StepEffect::none);
		throw core::StepStopped();
	});
	command.cancellable = true;
	command.stop = [&told] { told = true; };
	const auto stopped = run(command, input);
	LAPILLI_CHECK_EQ(stopped.code, 1);
	LAPILLI_CHECK(told);
	LAPILLI_CHECK(stopped.last().state == portus::ChainState::cancelled);
	LAPILLI_CHECK_EQ(stopped.steps().at("long"), std::string("cancelled"));
	LAPILLI_CHECK_EQ(stopped.steps().at("after"), std::string("skipped"));
}

LAPILLI_TEST("期限を過ぎたら timed_out で知らせ、次の段を始めない") {
	Pipe input;
	input.write(start_line(Json::object()));
	bool went_on = false;
	auto command = command_of([&](core::Steps& steps) -> Json {
		core::StepSequence stages(steps, steps.root(), {"long", "after"});
		stages.next();
		while (!steps.stopping()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
		stages.next();
		went_on = true;
		return Json::object();
	});
	command.timeout_ms = 30;
	const auto late = run(command, input);
	LAPILLI_CHECK_EQ(late.code, 1);
	LAPILLI_CHECK(!went_on && late.last().state == portus::ChainState::timed_out);
}

LAPILLI_TEST("読めない一行目と、項目の誤りは、何も始めずに断る") {
	const auto refused = [](const std::string& text, bool prepare_fails) {
		Pipe input;
		input.write(text);
		input.close_writer();
		bool ran = false;
		auto command = command_of([&ran](core::Steps&) {
			ran = true;
			return Json::object();
		});
		if (prepare_fails) command.prepare = [](const Json&) -> std::function<Json(core::Steps&)> { throw std::runtime_error("the value was secret"); };
		const auto out = run(command, input);
		LAPILLI_CHECK(!ran && out.code == 1 && out.lines.size() == 1 && out.lines[0].kind == portus::ChainLine::Kind::error);
		LAPILLI_CHECK(out.lines[0].notice->message.find("secret") == std::string::npos);
		return out.lines[0].notice->code;
	};
	const auto good = lapilli::json::stringify(start_line(Json::object())) + "\n";
	LAPILLI_CHECK_EQ(refused("", false), std::string("CHAIN_INVALID_ARGUMENT"));
	LAPILLI_CHECK_EQ(refused("not json\n", false), std::string("CHAIN_INVALID_ARGUMENT"));
	LAPILLI_CHECK_EQ(refused("{\"output\":\"/x\"}\n", false), std::string("CHAIN_INVALID_ARGUMENT"));
	LAPILLI_CHECK_EQ(refused(good, true), std::string("CHAIN_INVALID_ARGUMENT"));
}

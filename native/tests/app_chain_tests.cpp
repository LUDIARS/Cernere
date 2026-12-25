// Domain: process-chain
// 子プロセスの形 (標準入力の一行で始め、段の様子を一行ずつ返す) と、段の受付。

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <latch>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include <unistd.h>

#include "app/chain_desk.hpp"
#include "app/chain_lines.hpp"
#include "app/work_pool.hpp"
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

/** 書き込みを覚える保存先。failing の間は書けない。 */
class MemoryStore final : public app::chain::Store {
public:
	std::atomic<bool> failing = false, taken = false;
	bool open() override { return !taken; }
	bool held() override { return !taken; }
	void save(const portus::ChainRecord& record) override {
		if (failing) throw std::runtime_error("no storage");
		const std::lock_guard lock(mutex_);
		records_[record.key] = portus::to_json(record).dump();
	}
	void forget(const portus::ChainKey& key) override {
		const std::lock_guard lock(mutex_);
		records_.erase(key);
	}
	std::vector<portus::ChainRecord> load() override {
		if (failing) throw std::runtime_error("no storage");
		std::vector<portus::ChainRecord> out;
		const std::lock_guard lock(mutex_);
		for (const auto& [key, text] : records_) out.push_back(portus::parse_chain_record(portus::Json::parse(text)).value.value());
		return out;
	}
	/** 保存された、その段の状態。 */
	std::string status(const std::string& name) {
		for (const auto& record : load()) {
			for (const auto& row : record.envelope.trace) {
				if (row.name == name) return portus::to_string(row.status);
			}
		}
		return "(none)";
	}

private:
	std::mutex mutex_;
	std::map<portus::ChainKey, std::string> records_;
};

const portus::ChainPeer screen{"browser", "user-1"};
const portus::ChainKey screen_key{"browser", chain_id, "1"};

portus::ChainOperation durable_operation() {
	portus::ChainOperation operation;
	operation.operation = 7;
	operation.root_name = "sample-run";
	operation.timeout_ms = 60'000;
	operation.durable = true;
	return operation;
}

/** 1 回の要求。答えが来るまで待てる。受付より先に消えてもよいように、届いた答えは共有で持つ。 */
class Ask {
public:
	portus::ChainAdmission begin(app::chain::Desk& desk, const portus::ChainOperation& operation, const std::string& alone = {}, const std::string& chain = chain_id) {
		portus::ChainDestination to;
		to.connection = desk.connect({.send = [inbox = inbox_](const portus::ChainOutgoing& frame) {
			                              const std::lock_guard lock(inbox->mutex);
			                              inbox->frames.push_back(frame);
			                              inbox->arrived.notify_all();
		                              },
		                              .once = true});
		to.request_id = 1;
		to.encoding = portus::ChainEncoding::json;
		to.answer_only = true;
		portus::ChainContext context;
		context.chain = chain;
		return desk.accept(screen, operation, context, portus::chain_request_digest(operation.operation, 1, portus::Json::object()), to, alone);
	}
	portus::ChainOutgoing answer() {
		std::unique_lock lock(inbox_->mutex);
		LAPILLI_CHECK(inbox_->arrived.wait_for(lock, std::chrono::seconds(5), [this] { return !inbox_->frames.empty(); }));
		return inbox_->frames.front();
	}

private:
	struct Inbox {
		std::mutex mutex;
		std::condition_variable arrived;
		std::vector<portus::ChainOutgoing> frames;
	};
	std::shared_ptr<Inbox> inbox_ = std::make_shared<Inbox>();
};
const auto no_reason = [](const std::exception&) { return core::StepFailure{"internal"}; };

} // namespace

LAPILLI_TEST("残す操作は、段の始まりを保存してから外に触れ、保存した所までを答える") {
	MemoryStore store;
	app::chain::Desk desk({.store = &store});
	Ask early;
	LAPILLI_CHECK(early.begin(desk, durable_operation()).error == portus::ChainError::unavailable); // 前の記録を読むまでは断る
	LAPILLI_CHECK(!desk.stores());
	desk.restore([](std::uint16_t, std::uint16_t) { return nullptr; });
	LAPILLI_CHECK(desk.stores());
	Ask ask;
	LAPILLI_CHECK(ask.begin(desk, durable_operation()).kind == portus::ChainAdmission::Kind::started);
	desk.perform(screen_key, [&store](core::Steps& steps) {
		core::StepSequence stages(steps, steps.root(), {"charge"});
		stages.next();
		LAPILLI_CHECK_EQ(store.status("charge"), std::string("running"));
		stages.finish(std::nullopt, core::StepEffect::committed);
		return Json{{"ok", true}};
	}, no_reason);
	LAPILLI_CHECK(!ask.answer().error);
	LAPILLI_CHECK_EQ(store.status("sample-run"), std::string("succeeded"));
}

LAPILLI_TEST("記録の置き場を持つまでは、記録を残さない操作も、読むのも、取り消しも断る") {
	MemoryStore store;
	app::chain::Desk desk({.store = &store});
	auto operation = durable_operation();
	operation.durable = false;
	operation.cancellable = true;
	portus::ReadChainRequest read;
	read.chain = chain_id;
	read.call = "1";
	portus::CancelChainRequest cancel;
	cancel.chain = chain_id;
	cancel.call = "1";
	cancel.cancel_id = "c1";
	Ask early, ask;
	LAPILLI_CHECK(!desk.serving());
	LAPILLI_CHECK(early.begin(desk, operation).error == portus::ChainError::unavailable);
	LAPILLI_CHECK(desk.read(screen, read, {}) == portus::ChainError::unavailable);
	LAPILLI_CHECK(desk.cancel(screen, cancel).error == portus::ChainError::unavailable);
	desk.open(); // 記録は読めなかったが、置き場は持っている
	LAPILLI_CHECK(desk.serving() && !desk.stores());
	LAPILLI_CHECK(desk.read(screen, read, {}) == portus::ChainError::not_found);
	LAPILLI_CHECK(ask.begin(desk, operation).kind == portus::ChainAdmission::Kind::started);
}

LAPILLI_TEST("記録の置き場を失ったら、保存も答えもせず、待っている要求と後の要求を断る") {
	MemoryStore store;
	app::chain::Desk desk({.store = &store});
	desk.restore([](std::uint16_t, std::uint16_t) { return nullptr; });
	Ask ask;
	ask.begin(desk, durable_operation());
	bool stopped = false;
	try {
		desk.perform(screen_key, [&](core::Steps& steps) {
			core::StepSequence stages(steps, steps.root(), {"first", "second"});
			stages.next();
			store.taken = true;
			store.failing = true; // 接続が切れると、書くのも失敗する
			stages.next(); // 書けなかったところで、失ったと分かる
			return Json::object();
		}, no_reason);
	} catch (const core::StepStopped&) {
		stopped = true;
	}
	LAPILLI_CHECK(stopped && !desk.serving());
	LAPILLI_CHECK(ask.answer().error == portus::ChainError::unavailable);
	store.failing = false; // もう書けても、次に持ったプロセスの記録を上書きしない
	desk.lose();
	Ask after;
	LAPILLI_CHECK(after.begin(desk, durable_operation(), {}, "3f0e1c52-7b1d-4a55-9c1e-2a7f0a6d9b11").error == portus::ChainError::unavailable);
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	LAPILLI_CHECK_EQ(store.status("first"), std::string("running"));
}

LAPILLI_TEST("受付を保存できなければ、仕事を動かさずに unavailable を返す") {
	MemoryStore store;
	app::chain::Desk desk({.store = &store});
	desk.restore([](std::uint16_t, std::uint16_t) { return nullptr; });
	store.failing = true;
	Ask ask;
	LAPILLI_CHECK(ask.begin(desk, durable_operation()).kind == portus::ChainAdmission::Kind::started);
	LAPILLI_CHECK(ask.answer().error == portus::ChainError::unavailable);
	store.failing = false; // 後から書けるようになっても、断ったと答えた仕事は動かさない
	bool ran = false;
	bool stopped = false;
	try {
		desk.perform(screen_key, [&ran](core::Steps&) {
			ran = true;
			return Json::object();
		}, no_reason);
	} catch (const core::StepStopped&) {
		stopped = true;
	}
	LAPILLI_CHECK(stopped && !ran);
}

LAPILLI_TEST("同じ名前の仕事は、前の仕事が終わるまで断る") {
	MemoryStore store;
	app::chain::Desk desk({.store = &store});
	desk.restore([](std::uint16_t, std::uint16_t) { return nullptr; });
	const std::string second = "3f0e1c52-7b1d-4a55-9c1e-2a7f0a6d9b11";
	Ask one, two, three;
	LAPILLI_CHECK(one.begin(desk, durable_operation(), "person-1").kind == portus::ChainAdmission::Kind::started);
	LAPILLI_CHECK(two.begin(desk, durable_operation(), "person-1", second).error == portus::ChainError::busy);
	desk.perform(screen_key, [](core::Steps&) { return Json::object(); }, no_reason);
	LAPILLI_CHECK(three.begin(desk, durable_operation(), "person-1", second).kind == portus::ChainAdmission::Kind::started);
}

LAPILLI_TEST("閉じた受付は、途中の仕事に次の段を始めさせず、途中のまま残す") {
	MemoryStore store;
	{
		app::chain::Desk desk({.store = &store});
		desk.restore([](std::uint16_t, std::uint16_t) { return nullptr; });
		Ask ask;
		ask.begin(desk, durable_operation());
		try {
			desk.perform(screen_key, [&desk](core::Steps& steps) {
				core::StepSequence stages(steps, steps.root(), {"first", "second"});
				stages.next();
				desk.close();
				stages.next();
				return Json::object();
			}, no_reason);
			LAPILLI_CHECK(false);
		} catch (const core::StepStopped&) {
		}
	}
	LAPILLI_CHECK_EQ(store.status("first"), std::string("succeeded"));
	LAPILLI_CHECK_EQ(store.status("sample-run"), std::string("running"));
	const auto operation = durable_operation();
	app::chain::Desk next({.store = &store});
	next.restore([&operation](std::uint16_t, std::uint16_t) { return &operation; });
	LAPILLI_CHECK(next.state(screen_key) == portus::ChainState::failed);
}

LAPILLI_TEST("並べた仕事は全部終えてから戻り、最初の失敗を知らせる") {
	app::WorkPool pool(3);
	std::atomic<int> done = 0;
	std::vector<std::function<void()>> jobs;
	for (int i = 0; i < 20; ++i) {
		jobs.emplace_back([&done, i] {
			++done;
			if (i == 4) throw std::runtime_error("four");
		});
	}
	std::string failure;
	std::latch finished{1};
	// pool の仕事の中から呼んでも止まらない。
	pool.post([&] {
		try {
			pool.run_all(jobs, jobs.size());
		} catch (const std::exception& error) {
			failure = error.what();
		}
		finished.count_down();
	});
	finished.wait();
	LAPILLI_CHECK_EQ(done.load(), 20);
	LAPILLI_CHECK_EQ(failure, std::string("four"));
}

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

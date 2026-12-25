// Domain: process-chain
// @spec チェーンの運び / 仕事のスレッド
#include "app/work_pool.hpp"

#include <algorithm>
#include <exception>
#include <memory>
#include <utility>

#include <openssl/crypto.h>

#include "core/log.hpp"

namespace cr::app {

namespace {

/** run_all 1 回分。手伝いのスレッドが後から始まっても残るように、共有で持つ。 */
struct Batch {
	explicit Batch(std::vector<std::function<void()>> all) : jobs(std::move(all)), left(jobs.size()) {}

	/** 残りがある間、1 つずつ取って動かす。 */
	void help() {
		while (true) {
			std::size_t index = 0;
			{
				const std::lock_guard lock(mutex);
				if (next == jobs.size()) return;
				index = next++;
			}
			std::exception_ptr error;
			try {
				jobs[index]();
			} catch (const std::exception&) {
				error = std::current_exception();
			}
			const std::lock_guard lock(mutex);
			if (error && !first_error) first_error = error;
			if (--left == 0) finished.notify_all();
		}
	}

	const std::vector<std::function<void()>> jobs;
	std::mutex mutex;
	std::condition_variable finished;
	std::size_t next = 0, left;
	std::exception_ptr first_error;
};

} // namespace

WorkPool::WorkPool(std::size_t threads) {
	for (std::size_t i = 0; i < threads; ++i) threads_.emplace_back([this](const std::stop_token& stop) { work(stop); });
}

WorkPool::~WorkPool() {
	for (auto& thread : threads_) thread.request_stop();
}

void WorkPool::post(std::function<void()> job) {
	{
		const std::lock_guard lock(mutex_);
		jobs_.push_back(std::move(job));
	}
	ready_.notify_one();
}

void WorkPool::run_all(const std::vector<std::function<void()>>& jobs, std::size_t at_once) {
	if (jobs.empty()) return;
	const auto batch = std::make_shared<Batch>(jobs);
	const auto helpers = std::min({at_once, jobs.size(), threads_.size()}) - 1;
	for (std::size_t i = 0; i < helpers; ++i) post([batch] { batch->help(); });
	batch->help();
	std::unique_lock lock(batch->mutex);
	batch->finished.wait(lock, [&batch] { return batch->left == 0; });
	if (batch->first_error) std::rethrow_exception(batch->first_error);
}

void WorkPool::work(const std::stop_token& stop) {
	while (true) {
		std::unique_lock lock(mutex_);
		ready_.wait(lock, stop, [this] { return !jobs_.empty(); });
		if (stop.stop_requested()) break;
		auto job = std::move(jobs_.front());
		jobs_.pop_front();
		lock.unlock();
		try {
			job();
		} catch (const std::exception&) {
			core::log::error("[work] a job failed");
		}
	}
	OPENSSL_thread_stop(); // 外への HTTPS で作った、スレッドごとの状態を返す
}

} // namespace cr::app

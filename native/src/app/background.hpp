// Domain: platform-ops
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 2. 内部の仕組みの棚卸し / 2.1 起動順 (index.ts / bootstrap.ts)
#pragma once
// 要求の外で動かす仕事: 決まった間隔の仕事 (Periodic) と、応答を待たせない送信 (Background)。

#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>

#include "core/log.hpp"

namespace cr::app {

/** 前の回が終わってから interval 待って次を動かす (同時に 2 回は動かない)。失敗は種類だけを記録して次の回へ進む。 */
// Thread-safety: thread-compatible。run は専用のスレッドで 1 回ずつ動き、破棄は動いている回が終わるまで待つ (run の中から破棄しない)。
class Periodic {
public:
	Periodic(std::string name, std::chrono::milliseconds interval, std::function<void()> run)
	    : thread_([name = std::move(name), interval, run = std::move(run)](const std::stop_token& stop) {
		      std::mutex mutex;
		      std::condition_variable_any wait;
		      std::unique_lock lock(mutex);
		      while (true) {
			      wait.wait_for(lock, stop, interval, [] { return false; });
			      if (stop.stop_requested()) return;
			      try {
				      run();
			      } catch (const std::exception&) {
				      core::log::error("[" + name + "] periodic run failed");
			      }
		      }
	      }) {}

private:
	std::jthread thread_;
};

/**
 * 1 本のスレッドで順に送る。待ち行列には上限があり、あふれた分と終了時に残った分は捨てる
 * (無くてもよい知らせだけに使う。必ず届けるものは notification_outbox に積む)。
 */
// Thread-safety: thread-safe。post はどのスレッドからも、仕事の中からも呼べる。仕事は専用のスレッドで 1 つずつ動く。
class Background {
public:
	Background() : thread_([this](const std::stop_token& stop) { work(stop); }) {}

	/** 積めたら true。 */
	bool post(std::function<void()> job) {
		{
			const std::lock_guard lock(mutex_);
			if (jobs_.size() >= max_jobs) return false;
			jobs_.push_back(std::move(job));
		}
		ready_.notify_one();
		return true;
	}

private:
	static constexpr std::size_t max_jobs = 256;

	void work(const std::stop_token& stop) {
		while (true) {
			std::unique_lock lock(mutex_);
			ready_.wait(lock, stop, [this] { return !jobs_.empty(); });
			if (stop.stop_requested()) return;
			auto job = std::move(jobs_.front());
			jobs_.pop_front();
			lock.unlock();
			try {
				job();
			} catch (const std::exception&) {
				core::log::error("[background] job failed");
			}
		}
	}

	std::mutex mutex_;
	std::condition_variable_any ready_;
	std::deque<std::function<void()>> jobs_;
	std::jthread thread_; // 最後に作り、最初に止める
};

} // namespace cr::app

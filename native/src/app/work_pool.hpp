// Domain: process-chain
// @spec チェーンの運び / 仕事のスレッド
#pragma once
// 時間のかかる仕事を動かすスレッド。要求に答える worker とは分け、外の相手を待つ仕事が画面の操作を待たせないようにする。

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <stop_token>
#include <thread>
#include <vector>

namespace cr::app {

// Thread-safety: thread-safe。破棄は、動いている仕事が終わるまで待つ。始めていない仕事は捨てる。
class WorkPool {
public:
	explicit WorkPool(std::size_t threads);
	WorkPool(const WorkPool&) = delete;
	WorkPool& operator=(const WorkPool&) = delete;
	~WorkPool();

	/** 例外は、種類を問わず 1 行記録して捨てる。 */
	void post(std::function<void()> job);
	/**
	 * jobs を全部終えてから戻る。呼んだスレッドも加わり、空いているスレッドが手伝う (同時に at_once まで)。
	 * 1 つが失敗してもほかは続け、最後に最初の例外を投げる。pool の仕事の中から呼んでよい。
	 */
	void run_all(const std::vector<std::function<void()>>& jobs, std::size_t at_once);

private:
	void work(const std::stop_token& stop);

	std::mutex mutex_;
	std::condition_variable_any ready_;
	std::deque<std::function<void()>> jobs_;
	std::vector<std::jthread> threads_; // 最後に作り、最初に止める
};

} // namespace cr::app

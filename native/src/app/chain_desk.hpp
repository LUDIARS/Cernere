// Domain: process-chain
// @spec チェーンの運び / 受付
#pragma once
// ステートフルプロセスチェーンの受付 1 つ (AIFormat protocol/stateful-process-chain.md)。Portus の台帳 (ChainHost) に、
// 排他・時計・届け先・仕事の実行を付ける。認証、権限、項目の検査は、accept を呼ぶ側が先に済ませる。

#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>

#include "core/steps.hpp"
#include "portus/chain_host.hpp"

namespace cr::app::chain {

using lapilli::json::Json;

/** 答えと push の届け先。lock の中で呼ぶので、待たずに戻り、受付を呼び返さない。 */
using Sink = std::function<void(const portus::ChainOutgoing&)>;
/** 段を進め、根の data を返す。失敗は例外 (先に、その段を failed にしておく)。 */
using Work = std::function<Json(core::Steps&)>;
/** 段の外で失敗したときの理由。 */
using Explain = std::function<core::StepFailure(const std::exception&)>;

/** Portus の値にする。チェーンの値に使えない数 (小数など) は、木に入れるときに断られる。 */
portus::Json to_chain_value(const Json& value);

// Thread-safety: thread-safe。1 つのチェーンの perform は 1 回だけ呼ぶ。Steps は、perform の間だけ、どのスレッドからも使える。
class Desk {
public:
	struct Options {
		portus::ChainHostOptions host{};
		/** 動いている仕事を止める合図 (取り消し・期限・失効)。lock の中で呼ぶ。 */
		std::function<void(const portus::ChainKey&)> on_stop{};
	};
	explicit Desk(Options options);
	Desk(const Desk&) = delete;
	Desk& operator=(const Desk&) = delete;
	~Desk() = default;

	/** 届け先を登録し、使い回さない番号を返す。 */
	std::uint64_t connect(Sink sink);
	void disconnect(std::uint64_t connection);

	/** started なら、続けて perform を呼ぶ。 */
	portus::ChainAdmission accept(const portus::ChainPeer& peer, const portus::ChainOperation& operation, const portus::ChainContext& context,
	                              std::string digest, const portus::ChainDestination& from);
	/** 仕事をこのスレッドで進め、終わりを記録する。仕事の例外は、記録した後にそのまま投げる。 */
	void perform(const portus::ChainKey& key, const Work& work, const Explain& explain);
	portus::ChainHost::CancelResult cancel(const portus::ChainPeer& peer, const portus::CancelChainRequest& request);
	/** 今の状態。保持が終わっていれば nullopt。 */
	std::optional<portus::ChainState> state(const portus::ChainKey& key);

private:
	class TreeSteps;

	/** 木を触り、変化を届ける。木が無ければ no_unit。 */
	portus::ChainChange change(const portus::ChainKey& key, const std::function<portus::ChainChange(portus::ChainTree&, std::int64_t now)>& edit);
	void settle(const portus::ChainHostOutput& out);
	void watch(const std::stop_token& stop);

	const Options options_;
	std::mutex mutex_;
	std::condition_variable_any due_;
	portus::ChainHost host_;
	std::map<std::uint64_t, Sink> sinks_;
	std::uint64_t last_connection_ = 0;
	std::jthread timer_; // 最後に作り、最初に止める
};

} // namespace cr::app::chain

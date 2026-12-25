// Domain: process-chain
// @spec チェーンの運び / 受付
#pragma once
// ステートフルプロセスチェーンの受付 1 つ (AIFormat protocol/stateful-process-chain.md)。Portus の台帳 (ChainHost) に、
// 排他・時計・届け先・保存・仕事の実行を付ける。認証、権限、項目の検査は、accept を呼ぶ側が先に済ませる。

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <thread>

#include "app/chain_store.hpp"
#include "core/steps.hpp"
#include "portus/chain_host.hpp"

namespace cr::app::chain {

using lapilli::json::Json;

/** 答えと push の届け先。lock の中で呼ぶので、待たずに戻り、受付を呼び返さない。 */
struct Sink {
	std::function<void(const portus::ChainOutgoing&)> send;
	/** 要求の番号を使い終わった (それまでに同じ番号が来たら、相手の誤り)。 */
	std::function<void(std::uint32_t request_id)> released{};
	/** 答えを 1 つ送ったら、届け先を外す (HTTP の要求)。 */
	bool once = false;
};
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
		/** durable の操作の保存先。あれば、restore か open を呼ぶまで、どのチェーンも断る。無ければ、始めから受け、durable の操作だけを断る。 */
		Store* store = nullptr;
		/** 段を始める前に、保存が済むのを待つ上限。 */
		std::chrono::milliseconds save_wait{10'000};
	};
	explicit Desk(Options options);
	Desk(const Desk&) = delete;
	Desk& operator=(const Desk&) = delete;
	/** 残っている保存を書き終えてから戻る。perform が動いている間に壊さない。 */
	~Desk() = default;

	/** 前のプロセスの記録を戻し、受付を始める。保存先を自分だけのものにしてから、1 回呼ぶ。読めなければ例外で、受付は始まらない。 */
	void restore(const std::function<const portus::ChainOperation*(std::uint16_t operation, std::uint16_t version)>& find);
	/** 記録を戻せないまま受付を始める。durable の操作は断り続ける。 */
	void open();
	/** 保存先が自分だけのものでなくなった。保存も送信もせず、答えを待つ要求と、この後のすべての要求を unavailable で断る。戻らない。 */
	void lose();
	/** チェーンの要求を受けているか。 */
	[[nodiscard]] bool serving();
	/** 記録を残す操作を受け付けられるか。 */
	[[nodiscard]] bool stores();
	/** 新しい受付を断り、動いている仕事に次の段を始めさせない。途中のチェーンは、次の起動で interrupted になる。 */
	void close();

	/** 届け先を登録し、使い回さない番号を返す。 */
	std::uint64_t connect(Sink sink);
	void disconnect(std::uint64_t connection);

	/** started なら、続けて perform を呼ぶ。alone が空でなければ、同じ名前の仕事が動いている間は busy で断る。 */
	portus::ChainAdmission accept(const portus::ChainPeer& peer, const portus::ChainOperation& operation, const portus::ChainContext& context,
	                              const std::string& digest, const portus::ChainDestination& from, const std::string& alone = {});
	/** もう受け付けてある同じ要求なら答える。知らない要求なら nullopt (確かめを済ませてから accept を呼ぶ)。 */
	std::optional<portus::ChainAdmission> resume(const portus::ChainPeer& peer, const portus::ChainOperation& operation, const portus::ChainContext& context,
	                                             const std::string& digest, const portus::ChainDestination& from);
	/** 仕事をこのスレッドで進め、終わりを記録する。仕事の例外は、記録した後にそのまま投げる。 */
	void perform(const portus::ChainKey& key, const Work& work, const Explain& explain);
	/** 断るときだけ error を返す。 */
	std::optional<portus::ChainError> read(const portus::ChainPeer& peer, const portus::ReadChainRequest& request, const portus::ChainDestination& from);
	portus::ChainHost::CancelResult cancel(const portus::ChainPeer& peer, const portus::CancelChainRequest& request);
	/** 今の状態。保持が終わっていれば nullopt。 */
	std::optional<portus::ChainState> state(const portus::ChainKey& key);
	/** 利用者の証明が失効した。その人の仕事を止める。 */
	void revoke(const std::string& subject);

private:
	class TreeSteps;

	/** 木を触り、変化を届ける。木が無ければ no_unit。 */
	portus::ChainChange change(const portus::ChainKey& key, const std::function<portus::ChainChange(portus::ChainTree&, std::int64_t now)>& edit);
	/** 台帳が出したものを処理する (lock の中)。 */
	void settle(const portus::ChainHostOutput& out);
	/** once の届け先が、どのチェーンの答えを待っているかを覚える (lock の中)。 */
	void ask(const portus::ChainDestination& from, const portus::ChainKey& key);
	[[nodiscard]] bool closing();
	void watch(const std::stop_token& stop);
	/** 保存と削除を 1 つずつ行う。 */
	void keep(const std::stop_token& stop);
	bool save_one(std::unique_lock<std::mutex>& lock, const portus::ChainKey& key);
	/** 段の始まりが保存されるまで待つ。保存できなければ偽 (この段を始めない)。 */
	bool wait_saved(const portus::ChainKey& key);
	/** まだ一度も保存できていないチェーンを諦め、答えを待つ要求に unavailable を返す。 */
	void give_up_unsaved(const portus::ChainKey& key);
	/** 答えを待つ once の届け先に unavailable を返して外す。key が無ければ全部 (lock の中)。 */
	void refuse_asked(const portus::ChainKey* key);
	void drop_records();

	struct Saving {
		std::uint64_t saved_seq = 0;
		bool refused = false; // 受付を保存できなかったので、動かさない
	};
	struct Asked {
		portus::ChainKey key;
		portus::ChainDestination to;
	};

	const Options options_;
	std::mutex mutex_;
	std::condition_variable_any due_;
	portus::ChainHost host_;
	std::map<std::uint64_t, Sink> sinks_;
	std::uint64_t last_connection_ = 0;
	std::map<std::uint64_t, Asked> asked_; // once の届け先が待っているチェーン
	std::map<portus::ChainKey, std::string> alone_;
	std::map<portus::ChainKey, Saving> durable_;
	std::set<portus::ChainKey> to_save_, to_forget_;
	std::condition_variable_any work_, saved_;
	bool open_, storing_ = false, closed_ = false, lost_ = false;
	std::jthread keeper_, timer_; // 最後に作り、最初に止める
};

} // namespace cr::app::chain

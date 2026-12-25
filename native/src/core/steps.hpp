// Domain: process-chain
// @spec チェーンの運び / 段
#pragma once
// 時間のかかる仕事が、いまどの段にいるかを知らせる口。仕事の側は、チェーンの作りも運び方も知らない。
//
// 段は木になる。根 (Steps::root) の下に足し、始め、終わりか失敗を知らせる。何も知らせない Steps (silent_steps) を渡せば、
// 今までどおり最後の結果だけを返す仕事になる。

#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "lapilli/json.hpp"

namespace cr::core {

/** 段が終わったとき、外に何が残ったか。 */
enum class StepEffect { none, committed, partial, unknown };

struct StepFailure {
	std::string kind; // 小文字とハイフンの名前 (値や文を入れない)
	bool retryable = false;
	StepEffect effect = StepEffect::none;
};

struct StepPlan {
	std::string name;
	std::string after{};  // 先に終わるのを待つ、同じ親の段。空なら待たない
	std::string key{};    // 同じ名前の段が並ぶときの見分け
	bool required = true; // 偽なら、失敗しても親を失敗にしない
};

/** 止められた (取り消し・期限・証明の失効) ので、この先の段を始めない。 */
class StepStopped : public std::runtime_error {
public:
	StepStopped() : std::runtime_error("The operation was stopped") {}
};

class Steps {
public:
	virtual ~Steps() = default;
	[[nodiscard]] virtual std::string root() const = 0;
	/** 段を足し、その番号を返す。上限を超えたか、もう止められていれば StepStopped。 */
	virtual std::string add(const std::string& parent, const StepPlan& plan) = 0;
	/** 始める。始められなければ StepStopped (外に触れる前に呼ぶ)。 */
	virtual void begin(const std::string& step) = 0;
	/** 自分の分が終わった。子の失敗は、子から伝わる。 */
	virtual void done(const std::string& step, const std::optional<lapilli::json::Json>& result, StepEffect effect) = 0;
	virtual void failed(const std::string& step, const StepFailure& failure) = 0;
	/** 止められたので、途中でやめた。 */
	virtual void stopped(const std::string& step, StepEffect effect) = 0;
	/** 止めるように言われたか。長い仕事が、区切りのたびに見る。 */
	[[nodiscard]] virtual bool stopping() const = 0;
};

/** 何も知らせない Steps。 */
Steps& silent_steps();

/** 同じ親の下で、前から順に一つずつ進む段。 */
// Thread-safety: not thread-safe。1 つの仕事の中で使う。
class StepSequence {
public:
	/** 段を全部足す (まだ始めない)。 */
	StepSequence(Steps& steps, const std::string& parent, const std::vector<std::string>& names);

	/** 今の段を終え (あれば)、次の段を始める。 */
	void next(const std::optional<lapilli::json::Json>& result = std::nullopt, StepEffect effect = StepEffect::none);
	/** 今の段を終える。 */
	void finish(const std::optional<lapilli::json::Json>& result = std::nullopt, StepEffect effect = StepEffect::none);
	/** 今の段が失敗した。後ろの段は始まらない。段の外なら何もしない。 */
	void fail(const StepFailure& failure);
	/** 今の段を途中でやめた。段の外なら何もしない。 */
	void stop(StepEffect effect);
	/** 今の段の名前。段の外なら空。 */
	[[nodiscard]] std::string current() const { return open_ ? names_.at(at_ - 1) : std::string(); }
	/** 今の段の番号 (子を足すとき)。 */
	[[nodiscard]] const std::string& unit() const { return units_.at(at_ - 1); }

private:
	Steps& steps_;
	std::vector<std::string> names_, units_;
	std::size_t at_ = 0; // 次に始める段
	bool open_ = false;
};

} // namespace cr::core

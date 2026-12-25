// Domain: process-chain
// @spec チェーンの運び / 子プロセス
#pragma once
// 一回の仕事で終わるコマンドを、呼び出し元のプログラムの子プロセスとして動かす形 (AIFormat protocol/chain-carriage.md「子プロセス」)。
// 標準入力の最初の一行で項目と ctx を受け、段の様子を標準出力へ一行ずつ書く。人が読む文は、標準エラーと記録へ出す。

#include <cstdint>
#include <functional>
#include <string>

#include "core/steps.hpp"

namespace cr::app::chain {

struct LineCommand {
	std::string name; // 根の段の名前
	std::int64_t timeout_ms = 0;
	bool cancellable = false;
	/** ctx を除いた項目を確かめ、仕事を返す。項目の誤りは例外 (何も始めずに断る)。 */
	std::function<std::function<lapilli::json::Json(core::Steps&)>(const lapilli::json::Json& fields)> prepare;
	/** 取り消しか期限で、動いている仕事を止める。待たずに戻る。どのスレッドからも呼ばれる。 */
	std::function<void()> stop{};
	/** 段の外で失敗したときの理由。 */
	std::function<core::StepFailure(const std::exception&)> explain;
	/** 断った理由と失敗の理由 (人が読む文) を記録する。 */
	std::function<void(const std::exception&)> report{};
};

/** input (標準入力の番号) から読み、一行ずつ write へ渡す。成功なら 0、ほかは 1。 */
int run_lines(const LineCommand& command, int input, const std::function<void(const std::string& line)>& write);

} // namespace cr::app::chain

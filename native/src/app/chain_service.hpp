// Domain: process-chain
// @spec チェーンの運び / 画面
#pragma once
// 画面から始めるチェーン (AIFormat protocol/chain-carriage.md「画面」)。HTTPS で始め、HTTPS か /auth の WebSocket で続きを読む。
// 操作ごとの段は Definition で足す。ここは、本人の確かめ、受付、答えの形、仕事を動かすスレッドを受け持つ。

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>

#include "app/auth_http.hpp"
#include "app/chain_desk.hpp"
#include "app/config.hpp"
#include "app/dispatch.hpp"
#include "app/work_pool.hpp"
#include "lapilli/http/server.hpp"
#include "portus/chain_json.hpp"

namespace cr::app::chain {

/** 受け付ける前の確かめを通った、1 回の仕事。 */
struct Job {
	Work work;
	/** 同時に 1 つだけ動かすときの名前 (対象の人の番号など)。空なら、いくつでも動かす。 */
	std::string alone{};
};

/** 段の外の失敗の、ふつうの理由。 */
core::StepFailure explain_failure(const std::exception& error);

struct Definition {
	/** 台帳の宣言。operation は、一度決めたら使い回さない番号。 */
	portus::ChainOperation operation;
	/** POST の path。 */
	std::string path;
	/** 許可と監査に使う名前 (/auth の module と action)。 */
	std::string module, action;
	/** 操作ごとの権限と項目を確かめて、仕事を返す。だめなら AppError。まだ何も変えない。 */
	std::function<Job(CommandContext& ctx, const Json& fields)> prepare{};
	/** ログインしていない人の操作で、prepare の代わりに使う (module と action は要らない)。続きは、始めるときに画面が作った鍵で読む。 */
	std::function<Job(const AuthRequestCtx& ctx, const Json& fields)> prepare_guest{};
	/** 段の外で失敗したときの理由。 */
	Explain explain = explain_failure;
};

/** 呼び出し元のサービスの名前。画面はどれも同じ。 */
inline constexpr const char* screen_service = "browser";
/** ログイン前の画面。数の上限を分け、だれでも始められる操作が、ログインした人の操作を締め出さないようにする。 */
inline constexpr const char* guest_service = "browser-guest";

// Thread-safety: thread-safe (add は start の前だけ)。
class Service {
public:
	Service(io::Database& db, const Config& config, Dispatcher& dispatcher);
	Service(const Service&) = delete;
	Service& operator=(const Service&) = delete;
	~Service();

	void add(Definition definition);
	/**
	 * 記録の置き場を自分だけのものにし、前のプロセスの記録を戻して、受付を始める。1 回呼ぶ。
	 * ほかのプロセスが置き場を持っていれば、待たずに戻る。空くまで数秒ごとに試し、その間はチェーンの要求を断る。
	 * 記録の表が読めなければ、記録を残す操作だけを断る。
	 */
	void start();
	/** 新しい受付を断る。動いている仕事は、今の段を終えたらやめる。 */
	void close() { desk_.close(); }

	/** この要求を受け持つか。 */
	[[nodiscard]] bool owns(const lapilli::http::ServerRequest& request) const;
	/** 1 つの要求に答える (DB を待つので worker で呼ぶ)。reply は 1 回だけ、別のスレッドからも呼ばれる。 */
	void handle(const lapilli::http::ServerRequest& request, const AuthRequestCtx& context, const std::function<void(portus::ChainHttpAnswer)>& reply);

	Desk& desk() { return desk_; }
	/** 外を待つ仕事を並べて進めるための thread。 */
	WorkPool& pool() { return pool_; }

private:
	struct Caller {
		std::string user_id, binding;
		/** 記録の持ち主。ログインした人は利用者の番号、ログイン前の人は画面の鍵から作る。 */
		std::string subject;
		[[nodiscard]] bool is_guest() const { return user_id.empty(); }
		[[nodiscard]] portus::ChainPeer peer() const { return {is_guest() ? guest_service : screen_service, subject}; }
	};
	[[nodiscard]] Caller authenticate(const lapilli::http::ServerRequest& request) const;
	using Reply = std::function<void(portus::ChainHttpAnswer)>;
	void begin(const Definition& definition, const lapilli::http::ServerRequest& request, const AuthRequestCtx& context, const Reply& reply);
	[[nodiscard]] Job prepare(const Definition& definition, const Caller& caller, const Json& fields, const std::string& proof);
	void run(const Definition& definition, const portus::ChainKey& key, const Caller& caller, const Json& fields, const Job& job);
	portus::ChainDestination once(const Reply& reply);

	/** 置き場を取って、記録を戻す。取れなければ偽 (もう一度呼んでよい)。 */
	bool open_records();
	/** 取れるまで試し、取れたら、まだ自分のものかを確かめ続ける。 */
	void watch_records(const std::stop_token& stop, bool opened);

	io::Database& db_;
	const Config& config_;
	Dispatcher& dispatcher_;
	DatabaseStore store_;
	std::map<std::string, Definition> definitions_; // path ごと
	Desk desk_;
	WorkPool pool_; // desk の後に作り、先に止める (仕事は desk を使う)
	bool waiting_ = false; // 置き場を待っていることを、もう記録に書いた
	std::jthread watcher_; // 最後に作り、最初に止める
};

} // namespace cr::app::chain

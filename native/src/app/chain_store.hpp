// Domain: process-chain
// @spec チェーンの運び / 保存
#pragma once
// 再起動の後も残すチェーンの記録 (process_chains)。受付 (Desk) が、変わるたびに全体を書き直す。

#include <memory>
#include <string>
#include <vector>

#include "io/pg.hpp"
#include "portus/chain_host.hpp"

namespace cr::app::chain {

class Store {
public:
	virtual ~Store() = default;
	/** 置き場を、このプロセスだけのものにする。ほかのプロセスが持っていれば偽、置き場に届かなければ例外。偽と例外は、後でやり直せる。 */
	virtual bool open() = 0;
	/** まだこのプロセスのものか。一度偽になったら戻らない。 */
	virtual bool held() = 0;
	// 次の 3 つは、open が真を返してから呼ぶ。
	virtual void save(const portus::ChainRecord& record) = 0;
	virtual void forget(const portus::ChainKey& key) = 0;
	/** 残っている記録。読めないものは飛ばす。 */
	virtual std::vector<portus::ChainRecord> load() = 0;
};

/**
 * 読み書きと advisory lock に、同じ 1 本の接続を使う。接続が切れると lock も外れるが、そのときは書き込みも失敗するので、
 * 次に持ったプロセスの記録を上書きしない。このため、サーバーの接続のプールとは分ける。
 * DB との間に、transaction ごとに接続を替える中継を挟まないこと (held が lock を見つけられず、偽を返す)。
 */
// Thread-safety: open が真を返した後は thread-safe。open は 1 つのスレッドから呼ぶ。
class DatabaseStore final : public Store {
public:
	explicit DatabaseStore(std::string conninfo) : conninfo_(std::move(conninfo)) {}
	bool open() override;
	bool held() override;
	void save(const portus::ChainRecord& record) override;
	void forget(const portus::ChainKey& key) override;
	/** 長く触れていない記録は、読む前に消す (知らない操作の記録が残り続けないように)。 */
	std::vector<portus::ChainRecord> load() override;

private:
	const std::string conninfo_;
	std::unique_ptr<io::PgSession> session_;
};

} // namespace cr::app::chain

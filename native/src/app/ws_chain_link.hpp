// Domain: process-chain
// @spec チェーンの運び / 画面
#pragma once
// /auth の 1 接続で、チェーンの続きを読む (chain.read と chain.cancel)。接続の開け閉めと本人の確かめは WsSession が持つ。

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>

#include "portus/chain_host.hpp"

namespace cr::app::chain {

class Service;

// Thread-safety: handle と破棄は、接続の処理待ち行列の中から 1 つずつ。deliver は、受付の thread からも呼ばれる。
class ScreenLink {
public:
	/** deliver は 1 つのメッセージを並べる。待たずに戻る。 */
	ScreenLink(Service& service, std::string user_id, std::function<void(std::string message)> deliver);
	ScreenLink(const ScreenLink&) = delete;
	ScreenLink& operator=(const ScreenLink&) = delete;
	~ScreenLink();

	/** /auth のほかの用途に当たらないメッセージ。偽なら、相手の誤りなので接続を切る。 */
	[[nodiscard]] bool handle(const std::string& text);

private:
	/** 答えか push を待っている番号。受付の lock の中からも外す。 */
	struct Waiting {
		std::mutex mutex;
		std::set<std::uint32_t> ids;
	};

	void read(std::uint32_t request_id, const portus::ReadChainRequest& request);
	void cancel(std::uint32_t request_id, const portus::CancelChainRequest& request);
	void release(std::uint32_t request_id);

	Service& service_;
	const portus::ChainPeer peer_;
	const std::function<void(std::string message)> deliver_;
	const std::shared_ptr<Waiting> waiting_ = std::make_shared<Waiting>();
	std::uint64_t connection_ = 0;
};

} // namespace cr::app::chain

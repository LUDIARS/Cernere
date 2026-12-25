// Domain: process-chain
// @spec チェーンの運び / 画面
#include "app/ws_chain_link.hpp"

#include <utility>
#include <variant>

#include "app/chain_service.hpp"

namespace cr::app::chain {

ScreenLink::ScreenLink(Service& service, std::string user_id, std::function<void(std::string message)> deliver)
    : service_(service), peer_{screen_service, std::move(user_id)}, deliver_(std::move(deliver)) {
	connection_ = service_.desk().connect({
	    .send = [deliver = deliver_](const portus::ChainOutgoing& frame) { deliver(portus::chain_screen_message(frame)); },
	    .released =
	        [waiting = waiting_](std::uint32_t request_id) {
		        const std::lock_guard lock(waiting->mutex);
		        waiting->ids.erase(request_id);
	        },
	});
}

ScreenLink::~ScreenLink() { service_.desk().disconnect(connection_); }

bool ScreenLink::handle(const std::string& text) {
	const auto message = portus::parse_chain_screen_message(text);
	using Kind = portus::ChainScreenMessage::Kind;
	if (message.kind == Kind::other) return true;
	if (message.kind == Kind::broken) return false;
	{
		const std::lock_guard lock(waiting_->mutex);
		if (!waiting_->ids.insert(message.request_id).second) return false; // まだ答えていない番号を使い回した
	}
	if (const auto* asked = std::get_if<portus::ReadChainRequest>(&message.request)) {
		read(message.request_id, *asked);
	} else if (const auto* stop = std::get_if<portus::CancelChainRequest>(&message.request)) {
		cancel(message.request_id, *stop);
	} else {
		release(message.request_id);
		deliver_(portus::chain_screen_error(message.request_id, portus::chain_notice(portus::ChainError::invalid_argument)));
	}
	return true;
}

void ScreenLink::read(std::uint32_t request_id, const portus::ReadChainRequest& request) {
	const portus::ChainDestination to{.connection = connection_, .request_id = request_id, .encoding = portus::ChainEncoding::json};
	const auto error = service_.desk().read(peer_, request, to);
	if (!error) return; // 答えと続きは、受付が送る
	release(request_id);
	deliver_(portus::chain_screen_error(request_id, portus::chain_notice(*error)));
}

void ScreenLink::cancel(std::uint32_t request_id, const portus::CancelChainRequest& request) {
	const auto result = service_.desk().cancel(peer_, request);
	release(request_id);
	deliver_(result.error ? portus::chain_screen_error(request_id, portus::chain_notice(*result.error)) : portus::chain_screen_cancel_answer(request_id, result.reply));
}

void ScreenLink::release(std::uint32_t request_id) {
	const std::lock_guard lock(waiting_->mutex);
	waiting_->ids.erase(request_id);
}

} // namespace cr::app::chain

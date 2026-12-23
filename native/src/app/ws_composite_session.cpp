#include "app/ws_composite_session.hpp"

#include <exception>
#include <utility>

#include <boost/system/error_code.hpp>

#include "app/composite.hpp"
#include "core/time.hpp"

namespace cr::app::front {

CompositeWsSession::CompositeWsSession(std::shared_ptr<WsServer::Impl> server, std::string ticket)
    : WsChannel(server, server->limits.ws_max_message_bytes), timer_(timer_executor()), ticket_(std::move(ticket)) {}

std::chrono::seconds CompositeWsSession::idle_timeout() const { return std::chrono::seconds(60); }

void CompositeWsSession::cancel_timers() { timer_.cancel(); }

void CompositeWsSession::on_open_task() {
	run(std::nullopt);
	on_strand([self = self_as<CompositeWsSession>()] { self->arm_ping(); });
}

void CompositeWsSession::handle_text(const std::string& text) { run(text); }

void CompositeWsSession::arm_ping() {
	if (closed_.load()) return;
	timer_.expires_after(server_->limits.ping_interval);
	timer_.async_wait([self = self_as<CompositeWsSession>()](boost::system::error_code ec) {
		if (ec || self->closed_.load()) return;
		self->send(Json{{"type", "ping"}, {"ts", core::now_ms() / 1000}});
		self->arm_ping();
	});
}

void CompositeWsSession::run(const std::optional<std::string>& message) {
	if (closed_.load() || done_) return;
	auto& deps = server_->deps;
	AuthDeps auth{deps.db, deps.sessions, deps.config, &deps.projects};
	try {
		const auto reply = composite::process(auth, deps.mail, ticket_, message);
		for (const auto& item : reply.messages) send(item);
		if (reply.close != 0) {
			done_ = true;
			close_with(reply.close, reply.reason);
		}
	} catch (const std::exception&) {
		// 理由の詳しい中身は返さない (Node 版と同じ固定の文言)。
		done_ = true;
		send(Json{{"type", "error"}, {"retryable", false}, {"reason", "Device verification failed"}});
		close_with(4403, "Device verification failed");
	}
}

} // namespace cr::app::front

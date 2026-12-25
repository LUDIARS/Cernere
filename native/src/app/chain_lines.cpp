// Domain: process-chain
// @spec チェーンの運び / 子プロセス
#include "app/chain_lines.hpp"

#include <array>
#include <cerrno>
#include <exception>
#include <optional>
#include <stop_token>
#include <thread>
#include <utility>

#include <poll.h>
#include <unistd.h>

#include "app/chain_desk.hpp"
#include "portus/chain_json.hpp"

namespace cr::app::chain {

namespace {

/** 呼び出し元のプログラム。1 つの起動が 1 つのチェーンなので、見分けは要らない。 */
const portus::ChainPeer caller{"parent", {}};
constexpr std::uint16_t operation_number = 1; // 子プロセスでは送らない。台帳の中だけで使う
constexpr int read_poll_ms = 100;

/** 標準入力の行。止められるか、閉じるまで待つ。 */
class InputLines {
public:
	explicit InputLines(int input) : input_(input) {}

	std::optional<std::string> next(const std::stop_token& stop = {}) {
		while (!stop.stop_requested()) {
			if (auto line = reader_.next()) return line;
			if (reader_.failed()) return std::nullopt;
			pollfd waiting{input_, POLLIN, 0};
			const int ready = ::poll(&waiting, 1, read_poll_ms);
			if (ready < 0 && errno != EINTR) return std::nullopt;
			if (ready <= 0) continue;
			std::array<char, 4096> buffer{};
			const auto n = ::read(input_, buffer.data(), buffer.size());
			if (n < 0 && errno == EINTR) continue;
			if (n <= 0) return std::nullopt;
			reader_.append({buffer.data(), static_cast<std::size_t>(n)});
		}
		return std::nullopt;
	}

private:
	int input_;
	portus::ChainLineReader reader_;
};

/** 項目から ctx を除いたもの。 */
Json fields_of(const std::string& line) {
	Json fields = lapilli::json::parse(line);
	fields.erase("ctx");
	return fields;
}

} // namespace

int run_lines(const LineCommand& command, int input, const std::function<void(const std::string& line)>& write) {
	const auto refuse = [&write](portus::ChainError error, const std::string& message) {
		auto notice = portus::chain_notice(error);
		if (!message.empty()) notice.message = message;
		write(portus::chain_line_error(notice));
		return 1;
	};
	InputLines lines(input);
	const auto first = lines.next();
	const auto start = first ? portus::parse_chain_start(*first) : portus::ChainParsed<portus::ChainStart>{std::nullopt, "the first line is missing"};
	if (!start.value) return refuse(portus::ChainError::invalid_argument, start.problem);
	Work work;
	try {
		work = command.prepare(fields_of(*first));
	} catch (const std::exception& error) {
		if (command.report) command.report(error);
		return refuse(portus::ChainError::invalid_argument, "The fields are not valid for this command");
	}

	portus::ChainOperation operation;
	operation.operation = operation_number;
	operation.root_name = command.name;
	operation.timeout_ms = command.timeout_ms;
	operation.retain_ms = 0;
	operation.cancellable = command.cancellable;
	Desk::Options options;
	options.host.max_body_bytes = portus::kChainJsonMaxEnvelopeBytes;
	options.on_stop = [&command](const portus::ChainKey&) {
		if (command.stop) command.stop();
	};
	std::optional<portus::ChainState> last; // write と同じ lock の中で書き、仕事が終わってから読む
	Desk desk(std::move(options));
	portus::ChainDestination to;
	to.connection = desk.connect({.send = [&](const portus::ChainOutgoing& frame) {
		const auto line = portus::chain_line(frame);
		const auto sent = portus::parse_chain_line(line);
		if (sent.value && sent.value->envelope) last = sent.value->envelope->state;
		write(line);
	}});
	to.request_id = 1;
	to.encoding = portus::ChainEncoding::json;
	const auto& context = start.value->context;
	const auto admission = desk.accept(caller, operation, context, portus::chain_request_digest(operation.operation, operation.contract_version, start.value->params), to);
	if (admission.kind != portus::ChainAdmission::Kind::started) return refuse(admission.error, {});

	const std::jthread cancels([&](const std::stop_token& stop) {
		while (const auto line = lines.next(stop)) {
			const auto cancel = portus::parse_chain_line_cancel(*line);
			if (!cancel.value) continue; // 決まりに無い行は、仕事を止める理由にしない
			desk.cancel(caller, {context.chain, context.call, cancel.value->cancel_id, cancel.value->reason});
		}
	});
	try {
		desk.perform({caller.service, context.chain, context.call}, work, command.explain);
	} catch (const std::exception& error) {
		if (command.report) command.report(error);
	}
	desk.disconnect(to.connection); // ここから先は last を書かない
	return last == portus::ChainState::succeeded ? 0 : 1;
}

} // namespace cr::app::chain

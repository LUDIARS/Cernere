// Domain: process-chain
// @spec チェーンの運び / 画面
#include "app/chain_service.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <utility>

#include "app/auth_code.hpp"
#include "app/auth_http.hpp"
#include "app/passkey.hpp"
#include "core/jwt.hpp"
#include "core/log.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"

namespace cr::app::chain {

namespace {

using Request = lapilli::http::ServerRequest;
using portus::ChainError;

constexpr std::string_view chains_prefix = "/api/chains/";
constexpr std::string_view cancel_suffix = "/cancel";
/** 外の相手を待つ仕事を、同時に進める数。照合が 8 本を使っている間も、ほかの操作が進む。 */
constexpr std::size_t work_threads = 12;

Desk::Options desk_options(Store& store) {
	Desk::Options options;
	options.host.max_body_bytes = portus::kChainJsonMaxEnvelopeBytes;
	options.store = &store;
	return options;
}

std::string header(const Request& request, std::string_view name) { return request.header(name).value_or(std::string()); }

/** 操作の側が断った理由。status は今の口と同じ。 */
portus::ChainHttpAnswer refusal_of(const std::exception& error, bool is_development) {
	const auto failure = classify_error(error, is_development);
	const auto code = [&failure]() -> std::string {
		switch (failure.status) {
		case 400: return "INVALID_REQUEST";
		case 401: return "UNAUTHENTICATED";
		case 403: return "FORBIDDEN";
		case 404: return "NOT_FOUND";
		case 409: return "CONFLICT";
		case 429: return "RATE_LIMITED";
		case 503: return "UNAVAILABLE";
		default: return "INTERNAL";
		}
	}();
	return portus::chain_http_refusal(failure.status, {code, failure.status == 429 || failure.status >= 500, failure.message});
}

struct ChainPath {
	std::string chain, call;
	bool cancel = false;
};
/** /api/chains/{chain}/{call}[/cancel]。 */
std::optional<ChainPath> chain_path(std::string_view path) {
	if (!path.starts_with(chains_prefix)) return std::nullopt;
	path.remove_prefix(chains_prefix.size());
	ChainPath out;
	if (path.ends_with(cancel_suffix)) {
		out.cancel = true;
		path.remove_suffix(cancel_suffix.size());
	}
	const auto slash = path.find('/');
	if (slash == std::string_view::npos || path.find('/', slash + 1) != std::string_view::npos) return std::nullopt;
	out.chain = path.substr(0, slash);
	out.call = path.substr(slash + 1);
	return out;
}

/** 画面が作るチェーンの形 (chain は UUID、call は 1、数の上限は 256)。 */
bool is_screen_context(const portus::ChainContext& context) { return is_uuid(context.chain) && context.call == "1" && context.unit_limit == portus::kChainMaxUnits; }

/** ログインしていない人の鍵。画面が 32 バイトの乱数を base64url で書く。 */
std::optional<std::string> guest_subject(const Request& request) {
	const auto key = header(request, "x-cernere-chain-key");
	const auto bytes = lapilli::crypto::base64url_decode(key);
	if (!bytes || bytes->size() != 32) return std::nullopt;
	return "guest:" + lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(*bytes));
}

} // namespace

core::StepFailure explain_failure(const std::exception& error) {
	if (dynamic_cast<const io::DbError*>(&error) != nullptr) return {"database-failed", true, core::StepEffect::none};
	return {"internal", false, core::StepEffect::unknown};
}

Service::Service(io::Database& db, const Config& config, Dispatcher& dispatcher)
    : db_(db), config_(config), dispatcher_(dispatcher), store_(config.database_url), desk_(desk_options(store_)), pool_(work_threads) {}

Service::~Service() { close(); }

void Service::add(Definition definition) {
	// 取り消しの答えは保存を待たずに返すので、記録を残す操作には取り消しを付けない。
	if (definition.operation.durable && definition.operation.cancellable) throw std::logic_error("a durable chain cannot be cancellable: " + definition.path);
	auto path = definition.path;
	if (!definitions_.emplace(std::move(path), std::move(definition)).second) throw std::logic_error("the chain path is taken");
}

void Service::start() {
	const bool opened = open_records();
	watcher_ = std::jthread([this, opened](const std::stop_token& stop) { watch_records(stop, opened); });
}

bool Service::open_records() {
	const auto wait = [this](const char* why) {
		if (!std::exchange(waiting_, true)) core::log::warn(std::string("[chain] ") + why + "; chains are refused until the record store is free");
		return false;
	};
	try {
		if (!store_.open()) return wait("another process holds the record store");
	} catch (const std::exception&) {
		return wait("the record store cannot be reached");
	}
	try {
		desk_.restore([this](std::uint16_t operation, std::uint16_t version) -> const portus::ChainOperation* {
			const auto found = std::find_if(definitions_.begin(), definitions_.end(), [&](const auto& entry) {
				return entry.second.operation.operation == operation && entry.second.operation.contract_version == version;
			});
			return found == definitions_.end() ? nullptr : &found->second.operation;
		});
	} catch (const std::exception&) {
		if (!store_.held()) return wait("the record store was lost while reading");
		core::log::error("[chain] stored records are not available; operations that need them are refused (is the migration applied?)");
		desk_.open();
	}
	if (waiting_) core::log::info("[chain] the record store is free; chains are accepted");
	return true;
}

void Service::watch_records(const std::stop_token& stop, bool opened) {
	constexpr auto pause = std::chrono::seconds(2);
	std::mutex mutex;
	std::condition_variable_any tick;
	std::unique_lock lock(mutex);
	const auto stopped = [&] {
		tick.wait_for(lock, stop, pause, [] { return false; });
		return stop.stop_requested();
	};
	while (!opened) {
		if (stopped()) return;
		opened = open_records();
	}
	while (!stopped()) {
		if (store_.held()) continue;
		desk_.lose();
		return;
	}
}

bool Service::owns(const Request& request) const {
	if (const auto path = chain_path(request.path)) return request.method == (path->cancel ? "POST" : "GET");
	return request.method == "POST" && definitions_.contains(request.path);
}

void Service::handle(const Request& request, const AuthRequestCtx& context, const Reply& reply) {
	try {
		// 状態を変える要求は、自分の画面からだけ受ける (資格情報は Authorization だけで、cookie は見ない)。
		if (request.method == "POST" && !is_cernere_frontend_origin(config_, header(request, "origin"))) {
			reply(portus::chain_http_refusal(ChainError::forbidden));
			return;
		}
		if (const auto definition = definitions_.find(request.path); definition != definitions_.end()) {
			begin(definition->second, request, context, reply);
			return;
		}
		const auto path = chain_path(request.path).value();
		const auto peer = authenticate(request).peer();
		if (path.cancel) {
			const auto cancel = portus::parse_chain_http_cancel(path.chain, path.call, request.body);
			if (!cancel.value) return reply(portus::chain_http_refusal(ChainError::invalid_argument));
			const auto result = desk_.cancel(peer, *cancel.value);
			return reply(result.error ? portus::chain_http_refusal(*result.error) : portus::chain_http_cancel_answer(result.reply));
		}
		const auto read = portus::parse_chain_http_read(path.chain, path.call, request.query);
		if (!read.value) return reply(portus::chain_http_refusal(ChainError::invalid_argument));
		const auto to = once(reply);
		if (const auto error = desk_.read(peer, *read.value, to)) {
			desk_.disconnect(to.connection);
			reply(portus::chain_http_refusal(*error));
		}
	} catch (const std::exception& error) {
		reply(refusal_of(error, config_.is_development));
	}
}

Service::Caller Service::authenticate(const Request& request) const {
	const auto token = core::jwt::extract_bearer(header(request, "authorization"));
	if (!token) {
		if (auto guest = guest_subject(request)) return {{}, {}, std::move(*guest)};
		throw AppError(401, "Unauthorized: missing bearer token");
	}
	const auto user = verify_user_token(db_, config_, *token, core::now_ms() / 1000).at("sub").get<std::string>();
	return {user, http_action_binding(*token), user};
}

portus::ChainDestination Service::once(const Reply& reply) {
	portus::ChainDestination to;
	to.connection = desk_.connect({.send = [reply](const portus::ChainOutgoing& frame) { reply(portus::chain_http_answer(frame)); }, .once = true});
	to.request_id = 1;
	to.encoding = portus::ChainEncoding::json;
	to.answer_only = true;
	return to;
}

Job Service::prepare(const Definition& definition, const Caller& caller, const Json& fields, const std::string& proof) {
	const Dispatcher::HttpCall call{caller.user_id, caller.binding, definition.module, definition.action, fields};
	dispatcher_.authorize(call, proof);
	auto ctx = dispatcher_.context(caller.user_id, caller.binding);
	try {
		return definition.prepare(ctx, fields);
	} catch (const std::exception& error) {
		dispatcher_.record(call, std::string(error.what()));
		throw;
	}
}

void Service::begin(const Definition& definition, const Request& request, const AuthRequestCtx& origin, const Reply& reply) {
	const auto caller = authenticate(request);
	if (caller.is_guest() != static_cast<bool>(definition.prepare_guest)) return reply(portus::chain_http_refusal(ChainError::unauthenticated));
	const auto start = portus::parse_chain_start(request.body);
	if (!start.value || !is_screen_context(start.value->context)) return reply(portus::chain_http_refusal(ChainError::invalid_argument));
	const auto& context = start.value->context;
	const auto& operation = definition.operation;
	const auto peer = caller.peer();
	const auto digest = portus::chain_request_digest(operation.operation, operation.contract_version, start.value->params);
	const auto to = once(reply);
	const auto refused = [&](const portus::ChainHttpAnswer& answer) {
		desk_.disconnect(to.connection);
		reply(answer);
	};
	// 出し直しは、確かめをやり直さずに今の封筒で答える (1 回しか使えない証明を、もう一度求めない)。
	if (const auto known = desk_.resume(peer, operation, context, digest, to)) {
		if (known->kind == portus::ChainAdmission::Kind::refused) refused(portus::chain_http_refusal(known->error));
		return;
	}
	// 記録できないなら、一度しか使えない証明を使う前に断る。
	if (operation.durable && !desk_.stores()) return refused(portus::chain_http_refusal(ChainError::unavailable));
	Json fields = lapilli::json::parse(request.body);
	fields.erase("ctx");
	Job job;
	try {
		job = caller.is_guest() ? definition.prepare_guest(origin, fields) : prepare(definition, caller, fields, header(request, "x-cernere-action-proof"));
	} catch (const std::exception& error) {
		return refused(refusal_of(error, config_.is_development));
	}
	const auto admission = desk_.accept(peer, operation, context, digest, to, job.alone);
	if (admission.kind == portus::ChainAdmission::Kind::refused) return refused(portus::chain_http_refusal(admission.error));
	if (admission.kind != portus::ChainAdmission::Kind::started) return;
	const portus::ChainKey key{peer.service, context.chain, context.call};
	pool_.post([this, &definition, key, caller, fields = std::move(fields), job = std::move(job)] { run(definition, key, caller, fields, job); });
}

void Service::run(const Definition& definition, const portus::ChainKey& key, const Caller& caller, const Json& fields, const Job& job) {
	bool recorded = false;
	const auto record = [&](const std::optional<std::string>& failure) {
		if (std::exchange(recorded, true) || caller.is_guest()) return; // 監査は、利用者の番号で引く。ログイン前の操作は、操作の側が出来事として残す
		dispatcher_.record({caller.user_id, caller.binding, definition.module, definition.action, fields}, failure);
	};
	// 終わりを画面に知らせる前に、監査に残す。
	const auto audited = [&](core::Steps& steps) {
		try {
			auto data = job.work(steps);
			record(std::nullopt);
			return data;
		} catch (const std::exception& error) {
			record(error.what());
			throw;
		}
	};
	try {
		desk_.perform(key, audited, definition.explain);
	} catch (const std::exception& error) {
		record(error.what()); // 始まる前に止められた
	}
}

} // namespace cr::app::chain

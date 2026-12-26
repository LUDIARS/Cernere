// Domain: service-link
// @spec サービス間の接続の API
#include "wire/service_link.hpp"

#include <algorithm>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

#include <celeritas/node.hpp>

#include "app/work_pool.hpp"
#include "core/bcrypt.hpp"
#include "core/integer.hpp"
#include "core/log.hpp"
#include "core/time.hpp"
#include "portus/cbor.hpp"
#include "portus/service_session.hpp"
#include "portus/service_trust.hpp"
#include "portus/tls_mutual.hpp"
#include "wire/service_book.hpp"
#include "wire/service_commands.hpp"

namespace cr::wire {

namespace {

using portus::Json;
using Clock = std::chrono::steady_clock;
using celeritas::Reply;
using celeritas::Request;
using Operation = portus::ServiceLinkOperation;
constexpr auto command_operation = static_cast<Operation>(0x0504); // セッションの操作ではないので、Portus の一覧には無い

/** 契約の error (spec/interface/service-link.md)。 */
enum class Code : std::uint16_t {
	version_unsupported = 0x0501,
	unauthenticated = 0x0502,
	invalid_argument = 0x0503,
	forbidden = 0x0504,
	closed = 0x0505,
	busy = 0x0506,
	unavailable = 0x0507,
	command_failed = 0x0508,
};
constexpr std::uint16_t number(Code code) { return static_cast<std::uint16_t>(code); }

/** 要求そのものを断る理由。 */
struct Refused {
	Code code;
	const char* message;
	bool retryable = false;
};

constexpr std::int64_t open_failures = 10, open_window_secs = 60; // 1 つのサービスが、間違えた資格で開こうとしてよい回数
constexpr std::size_t max_text = 256;
constexpr std::size_t command_threads = 6; // 操作を同時に動かす数。DB の接続 (10) を使い切らない

/** 決めた項目だけの、文字列の入力。 */
std::vector<std::string> texts(const Json& params, std::initializer_list<const char*> keys) {
	std::vector<std::string> out;
	for (const char* key : keys) {
		const auto* value = params.find(key);
		if (value == nullptr || !value->is_string() || value->as_string().size() > max_text) throw Refused{Code::invalid_argument, "bad params"};
		out.push_back(value->as_string());
	}
	if (params.members().size() != out.size()) throw Refused{Code::invalid_argument, "bad params"};
	return out;
}

/** module か action の名前。 */
std::string name(const Json& params, const char* key) {
	const auto* value = params.find(key);
	if (value == nullptr || !value->is_string() || value->as_string().empty() || value->as_string().size() > max_text ||
	    !std::ranges::all_of(value->as_string(), [](char c) { return c > ' ' && c < '\x7f'; })) {
		throw Refused{Code::invalid_argument, "bad params"};
	}
	return value->as_string();
}

CommandRequest command_request(const Json& params) {
	CommandRequest out{name(params, "module"), name(params, "action"), {}};
	const auto* payload = params.find("payload");
	if (payload != nullptr && !payload->is_string()) throw Refused{Code::invalid_argument, "bad params"};
	if (params.members().size() != (payload == nullptr ? 2U : 3U)) throw Refused{Code::invalid_argument, "bad params"};
	if (payload != nullptr) out.payload = payload->as_string();
	return out;
}

std::string encoded(const Json& body) {
	auto bytes = portus::cbor_encode(body);
	if (!bytes.bytes) throw std::runtime_error("cannot encode an answer");
	return *std::move(bytes.bytes);
}

/** 失敗の種類を 1 つだけ入れた診断。 */
std::string diagnosis(const std::string& code) {
	auto list = Json::array();
	list.push_back(Json::object({{"code", code}}));
	return encoded(list);
}

/** 一般の待受と同じ機械の口で受ける。 */
std::string listen_address(const app::Config& config) {
	if (config.listen_hosts.empty()) return "0.0.0.0";
	return config.listen_hosts.front() == "localhost" ? "127.0.0.1" : config.listen_hosts.front();
}

struct Waiter {
	Reply reply;
	std::string revision;
	Clock::time_point due;
};
struct Session {
	std::string id, key;
	std::int64_t generation = 0;
	Clock::time_point seen{};
	std::optional<Waiter> waiter{};
};

} // namespace

struct ServiceLink::Impl {
	io::Database& db;
	app::SessionStore& store;
	const app::Config& config;
	const ServiceCommands commands;
	const LinkTimes times;
	std::string key_sha256{};
	portus::ServiceTrust trust{own_service};

	std::mutex mutex{};
	ServiceBook book{};                                       // mutex
	Clock::time_point read_at{};                              // mutex。最後に DB を読めた時刻
	std::map<std::string, Session, std::less<>> sessions{};   // mutex。サービス → 今のセッション
	std::unique_ptr<celeritas::Node> node{};
	app::WorkPool pool{command_threads}; // 接続を受ける糸と分け、長い操作が、ほかのサービスのセッションを待たせないようにする
	std::jthread ticker{}; // 最後に作り、最初に止める

	Impl(const app::AuthDeps& deps, const app::ProjectDispatcher& dispatcher, LinkTimes link_times, std::string local_name)
	    : db(deps.db), store(deps.sessions), config(deps.config), commands(deps, dispatcher), times(link_times) {
		if (deps.projects == nullptr || deps.external == nullptr) throw std::logic_error("service link: projects and external are required");
		if (!config.service_link || !config.paseto) throw std::runtime_error("service link: the key and the PASETO keys are required");
		celeritas::NodeOptions options;
		options.service = own_service;
		options.local_name = std::move(local_name);
		options.identity.private_key_pem = config.service_link->private_key_pem;
		options.identity.certificate_pem = portus::tls_self_signed(options.identity.private_key_pem);
		key_sha256 = portus::tls_key_sha256(options.identity.certificate_pem).value();
		options.peer_check = [this](const celeritas::PeerKey& key) { return trust.service_for_key(key.sha256); };
		options.verify = [this](const celeritas::Credentials& credentials) { return verify(credentials); };
		add(options, Operation::open_session, [this](const Request& request, const Reply& reply) { open(request, reply); });
		add(options, Operation::issue_service_auth, [this](const Request& request, const Reply& reply) { issue(request, reply); });
		add(options, Operation::wait_register, [this](const Request& request, const Reply& reply) { wait(request, reply); });
		add(options, command_operation, [this](const Request& request, const Reply& reply) { command(request, reply); });
		if (config.service_link->port) {
			options.remote = celeritas::RemoteListener{.address = listen_address(config),
			                                           .port = static_cast<std::uint16_t>(*config.service_link->port)};
		}
		options.log = [](const std::string& line) { core::log::warn("[service-link] " + line); };
		reload();
		auto started = celeritas::Node::start(std::move(options));
		if (!started.node) throw std::runtime_error("service link: cannot listen: " + std::string(celeritas::to_string(started.error)));
		node = std::move(started.node);
		ticker = std::jthread([this](const std::stop_token& stop) { tick(stop); });
	}
	~Impl() {
		ticker.request_stop();
		if (ticker.joinable()) ticker.join();
		if (node) node->stop();
	}
	Impl(const Impl&) = delete;
	Impl& operator=(const Impl&) = delete;

	template <class Handler>
	static void add(celeritas::NodeOptions& options, Operation operation, Handler handler) {
		celeritas::Operation out;
		out.number = static_cast<std::uint16_t>(operation);
		out.contract_versions = {portus::kServiceLinkVersion};
		out.errors = {.version_unsupported = number(Code::version_unsupported),
		              .unauthenticated = number(Code::unauthenticated),
		              .busy = number(Code::busy),
		              .unavailable = number(Code::unavailable)};
		out.handle = [handler = std::move(handler)](Request&& request, const Reply& reply) {
			try {
				handler(request, reply);
			} catch (const Refused& refused) {
				refuse(reply, refused);
			}
		};
		options.operations.push_back(std::move(out));
	}
	static void refuse(const Reply& reply, const Refused& refused) {
		reply.refuse({.code = number(refused.code), .retryable = refused.retryable, .message = refused.message});
	}

	// ── 資格 ──

	std::optional<celeritas::Caller> verify(const celeritas::Credentials& c) {
		if (!c.subject_auth.empty()) return std::nullopt; // どの操作も、利用者を受けない
		const bool ok = c.operation == static_cast<std::uint16_t>(Operation::open_session)
		                    ? knows_secret(c.connected_service, c.service_auth)
		                    : trust.accepts({c.service_auth, c.connected_service, c.connected_key});
		if (!ok) return std::nullopt;
		return celeritas::Caller{.service = c.connected_service};
	}
	/** "client id:client secret" が、接続の相手のサービスのものか。接続の鍵と両方が揃ったときだけ通る。 */
	bool knows_secret(const std::string& service, const std::string& credential) {
		const auto limit = "service_link:open:" + service;
		if (store.is_rate_limited(limit, open_failures)) return false;
		const auto split = credential.find(':');
		const auto rows = split == std::string::npos ? io::PgRows{}
		                                             : db.query("SELECT client_secret_hash FROM managed_projects WHERE client_id = $1 AND storage_slug = $2 AND is_active",
		                                                        {credential.substr(0, split), service});
		if (!rows.empty() && core::bcrypt::compare(credential.substr(split + 1), rows.rows[0][0].value_or(""))) return true;
		store.record_rate_limit_hit(limit, open_window_secs);
		core::log::warn("[service-link] refused to open a session: " + service);
		return false;
	}
	/** audience のサービスを、この鍵の接続から呼ぶための資格。 */
	Json credential(const std::string& service, const LinkedService& caller, const std::string& key, const std::string& audience) const {
		const auto now = core::now_ms();
		constexpr std::int64_t lasts = app::service_paseto_ttl_sec * 1000;
		const app::Json claims{{"kind", "service"}, {"sub", service}, {"aud", audience}, {"scope", caller.scopes}, {"cnf", app::Json{{"spki", key}}},
		                       {"gen", caller.generation}, {"iat", core::to_iso8601(now)}, {"exp", core::to_iso8601(now + lasts)}, {"jti", app::random_uuid()}};
		return Json::object({{"token", core::paseto::sign(*config.paseto, claims)}, {"expiresInMs", lasts}});
	}

	// ── 操作 ──

	void open(const Request& request, const Reply& reply) {
		const auto& service = request.caller.service;
		const auto key = texts(request.params, {"key"}).front();
		std::optional<Waiter> replaced;
		LinkedService caller;
		Session session{app::random_uuid(), key, 0, Clock::now(), {}};
		Json answer;
		{
			const std::lock_guard lock(mutex);
			const auto& found = known(service);
			if (std::ranges::find(found.keys, key) == found.keys.end()) throw Refused{Code::forbidden, "the key is not registered"};
			caller = found;
			session.generation = caller.generation;
			answer = Json::object({{"session", session.id}, {"register", book.view(service, config.paseto->verify_keys)}});
			auto& slot = sessions[service];
			replaced = std::exchange(slot.waiter, std::nullopt);
			slot = std::move(session);
		}
		if (replaced) refuse(replaced->reply, closed);
		const auto own = credential(service, caller, key, own_service);
		answer.set("token", own.at("token"));
		answer.set("expiresInMs", own.at("expiresInMs"));
		reply.finish(encoded(answer));
		app::log_auth_event("service_link.open", app::Json{{"service", service}});
	}

	void issue(const Request& request, const Reply& reply) {
		const auto& service = request.caller.service;
		const auto params = texts(request.params, {"session", "audience"});
		LinkedService caller;
		std::string key;
		{
			const std::lock_guard lock(mutex);
			caller = known(service);
			auto& session = opened(service, params[0]);
			if (!book.may_call(service, params[1])) throw Refused{Code::forbidden, "not allowed to call the service"};
			key = session.key;
		}
		reply.finish(encoded(credential(service, caller, key, params[1])));
	}

	void wait(const Request& request, const Reply& reply) {
		const auto& service = request.caller.service;
		const auto params = texts(request.params, {"session", "revision"});
		std::optional<Waiter> replaced;
		std::optional<Json> changed;
		{
			const std::lock_guard lock(mutex);
			known(service);
			auto& session = opened(service, params[0]);
			session.seen = Clock::now();
			replaced = std::exchange(session.waiter, std::nullopt);
			changed = change(service, params[1]);
			if (!changed) session.waiter = Waiter{reply, params[1], request.received_at + times.hold};
		}
		if (replaced) replaced->reply.finish(encoded(Json::object()));
		if (changed) reply.finish(encoded(*changed));
	}

	void command(const Request& request, const Reply& reply) {
		CommandCaller caller;
		{
			const std::lock_guard lock(mutex);
			const auto& found = known(request.caller.service);
			caller = {found.project_key, found.client_id, found.generation};
		}
		pool.post([this, reply, caller = std::move(caller), asked = command_request(request.params)] {
			const auto outcome = commands.run(caller, asked);
			if (outcome.ok()) {
				reply.finish(encoded(Json::object({{"result", outcome.result}})));
			} else {
				reply.refuse({.code = number(Code::command_failed), .retryable = outcome.retryable, .message = outcome.message,
				              .diagnostics = diagnosis(outcome.code)});
			}
		});
	}

	/** 今の登録。mutex の中で呼ぶ。DB をしばらく読めていなければ、古い登録で答えない。 */
	const LinkedService& known(const std::string& service) {
		if (Clock::now() - read_at > times.stale) throw unavailable;
		const auto* found = book.find(service);
		if (found == nullptr) throw closed;
		return *found;
	}
	Session& opened(const std::string& service, const std::string& id) {
		const auto found = sessions.find(service);
		if (found == sessions.end() || found->second.id != id) throw closed;
		return found->second;
	}
	/** revision の後に一覧が変わっていれば、その答え。 */
	std::optional<Json> change(const std::string& service, const std::string& revision) const {
		auto view = book.view(service, config.paseto->verify_keys);
		if (view.at("revision").as_string() == revision) return std::nullopt;
		return Json::object({{"register", std::move(view)}});
	}
	static constexpr Refused closed{Code::closed, "the session is closed"};
	static constexpr Refused unavailable{Code::unavailable, "the register cannot be read now", true};

	// ── 登録の変化 ──

	/** 台帳を読み直す。前と同じなら false。 */
	bool reload() {
		const auto asked = Clock::now();
		auto next = ServiceBook::load(db);
		{
			const std::lock_guard lock(mutex);
			read_at = asked;
			if (next == book) return false;
		}
		if (!trust.replace(next.own(config.paseto->verify_keys))) throw std::runtime_error("the register is inconsistent");
		const std::lock_guard lock(mutex);
		book = std::move(next);
		return true;
	}

	void tick(const std::stop_token& stop) {
		std::mutex idle;
		std::condition_variable_any wake;
		bool failing = false;
		while (true) {
			{
				std::unique_lock lock(idle);
				wake.wait_for(lock, stop, times.look, [] { return false; });
			}
			if (stop.stop_requested()) return;
			try {
				if (reload()) node->recheck_peers();
				if (std::exchange(failing, false)) core::log::info("[service-link] the register can be read again");
			} catch (const std::exception&) {
				// 例外の文言には SQL の値が混ざり得るので出さない。
				if (!std::exchange(failing, true)) core::log::error("[service-link] cannot read the register");
			}
			settle();
		}
	}

	/** 待っている要求のうち、答えられるものに答え、続けられないセッションを終える。 */
	void settle() {
		struct Answer {
			Reply reply;
			std::optional<Json> body{};
			std::optional<Refused> refused{};
		};
		std::vector<Answer> answers;
		{
			const std::lock_guard lock(mutex);
			const auto now = Clock::now();
			const bool stale = now - read_at > times.stale;
			std::erase_if(sessions, [&](auto& entry) {
				auto& [service, session] = entry;
				const auto* caller = book.find(service);
				const bool ended = caller == nullptr || caller->generation != session.generation || std::ranges::find(caller->keys, session.key) == caller->keys.end();
				auto& waiter = session.waiter;
				if (!waiter) return ended || now - session.seen > times.silence;
				if (ended || !waiter->reply.open()) {
					answers.push_back({waiter->reply, {}, closed});
					return true;
				}
				if (stale) {
					answers.push_back({waiter->reply, {}, unavailable});
				} else if (auto changed = change(service, waiter->revision)) {
					answers.push_back({waiter->reply, std::move(changed)});
				} else if (now >= waiter->due) {
					answers.push_back({waiter->reply, Json::object()});
				} else {
					return false;
				}
				waiter.reset();
				session.seen = now;
				return false;
			});
		}
		for (const auto& answer : answers) {
			if (answer.refused) {
				refuse(answer.reply, *answer.refused);
			} else {
				answer.reply.finish(encoded(*answer.body));
			}
		}
	}
};

ServiceLink::ServiceLink(const app::AuthDeps& deps, const app::ProjectDispatcher& dispatcher, LinkTimes times, std::string local_name)
    : impl_(std::make_unique<Impl>(deps, dispatcher, times, std::move(local_name))) {}
ServiceLink::~ServiceLink() = default;
std::uint16_t ServiceLink::remote_port() const { return impl_->node->remote_port(); }
const std::string& ServiceLink::key_sha256() const { return impl_->key_sha256; }

} // namespace cr::wire

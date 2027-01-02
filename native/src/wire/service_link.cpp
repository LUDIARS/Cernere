// Domain: service-link
// @spec サービス間の接続の API
#include "wire/service_link.hpp"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

#include <celeritas/node.hpp>

#include "app/service.hpp"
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
#include "wire/delegation.hpp"
#include "wire/service_commands.hpp"
#include "wire/subject_ledger.hpp"

namespace cr::wire {

namespace {

using portus::Json;
using Clock = std::chrono::steady_clock;
using celeritas::Reply;
using celeritas::Request;
using Operation = portus::ServiceLinkOperation;
// Portus の一覧に無い操作。
constexpr auto command_operation = static_cast<Operation>(0x0504);
constexpr auto issue_subject = static_cast<Operation>(0x0505);
constexpr auto check_subject = static_cast<Operation>(0x0506);
constexpr auto wait_subject = static_cast<Operation>(0x0507);
constexpr auto end_subject = static_cast<Operation>(0x0508);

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
	subject_unauthenticated = 0x0509,
	subject_forbidden = 0x050a,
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
constexpr std::size_t subject_threads = 1; // 利用者の証明の発行と照会。長い操作の後ろに並ばせない
constexpr std::int64_t proof_lasts = 5 * 60 * 1000;
constexpr std::size_t max_proof = 16384, max_actions = 32, max_action = 128, max_release = 4096;
constexpr const char* proof_kind = "user_for_service";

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

/** 必須の、空でない文字列。 */
std::string text(const Json& params, const char* key, std::size_t longest) {
	const auto* value = params.find(key);
	if (value == nullptr || !value->is_string() || value->as_string().empty() || value->as_string().size() > longest) throw Refused{Code::invalid_argument, "bad params"};
	return value->as_string();
}
std::int64_t count(const Json& value) {
	constexpr double largest = 9007199254740991; // これより大きい整数は、正確に運べない
	if (!value.is_number() || !(value.as_number() >= 0 && value.as_number() <= largest) || std::trunc(value.as_number()) != value.as_number()) {
		throw Refused{Code::invalid_argument, "bad params"};
	}
	return static_cast<std::int64_t>(value.as_number());
}

struct SubjectAsk {
	std::string session, audience;
	app::Json proof; // セッションの証明
	std::set<std::string> actions;
};
SubjectAsk subject_ask(const Json& params) {
	SubjectAsk out{text(params, "session", max_text), text(params, "audience", max_text),
	               app::Json{{"projectToken", text(params, "projectToken", max_proof)}, {"sessionBinding", text(params, "sessionBinding", max_text)}}, {}};
	const auto* actions = params.find("actions");
	if (actions == nullptr || !actions->is_array() || actions->items().empty() || actions->items().size() > max_actions || params.members().size() != 5) {
		throw Refused{Code::invalid_argument, "bad params"};
	}
	for (const auto& action : actions->items()) {
		if (!action.is_string() || action.as_string().empty() || action.as_string().size() > max_action || !out.actions.insert(action.as_string()).second) {
			throw Refused{Code::invalid_argument, "bad params"};
		}
	}
	return out;
}
struct SubjectWait {
	std::string session;
	std::int64_t after = 0;
	std::set<std::int64_t> release;
};
SubjectWait subject_wait(const Json& params) {
	SubjectWait out{text(params, "session", max_text), 0, {}};
	const auto* after = params.find("after");
	const auto* release = params.find("release");
	if (after == nullptr || params.members().size() != (release == nullptr ? 2U : 3U)) throw Refused{Code::invalid_argument, "bad params"};
	out.after = count(*after);
	if (release != nullptr) {
		if (!release->is_array() || release->items().size() > max_release) throw Refused{Code::invalid_argument, "bad params"};
		for (const auto& number : release->items()) out.release.insert(count(number));
	}
	return out;
}
Json revocations(const Revocations& news) {
	auto logins = Json::array();
	for (const auto& login : news.logins) logins.push_back(login);
	return Json::object({{"seq", news.seq}, {"revoked", std::move(logins)}});
}

/** 利用者の側の理由で断られたか。そうでなければ、内部の失敗。 */
bool denies(const app::AppError& error) { return error.status() < 500 || error.status() == 501; }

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

/** 別の PC から受けるアドレス。決めていなければ、一般の待受の先頭と同じ。 */
std::string listen_address(const app::Config& config) {
	if (!config.service_link->host.empty()) return config.service_link->host;
	if (config.listen_hosts.empty()) return "0.0.0.0";
	return config.listen_hosts.front() == "localhost" ? "127.0.0.1" : config.listen_hosts.front();
}

/** 自分の鍵と、受ける場所。 */
celeritas::NodeOptions endpoint(const app::Config& config, std::uint16_t port) {
	celeritas::NodeOptions out;
	out.service = own_service;
	out.identity.private_key_pem = config.service_link->private_key_pem;
	out.identity.certificate_pem = portus::tls_self_signed(out.identity.private_key_pem);
	if (config.service_link->port) out.remote = celeritas::RemoteListener{.address = listen_address(config), .port = port};
	return out;
}
std::unique_ptr<celeritas::Node> listening(celeritas::NodeOptions options) {
	const auto address = options.remote ? options.remote->address : std::string();
	auto started = celeritas::Node::start(std::move(options));
	if (started.node) return std::move(started.node);
	std::string why(celeritas::to_string(started.error));
	if (started.error == celeritas::SetupError::Local) {
		why = "the folder for services on this machine ($XDG_RUNTIME_DIR/celeritas, or /tmp/celeritas-<uid>) must be writable and belong only to this user, "
		      "and no other Cernere may be using it";
	} else if (started.error == celeritas::SetupError::Remote) {
		why = "cannot use " + address + " (CERNERE_SERVICE_LINK_HOST, or the first LISTEN_HOST) with CERNERE_SERVICE_LINK_PORT";
	}
	throw std::runtime_error("cannot listen for services: " + why);
}

struct Waiter {
	Reply reply;
	std::string revision;
	Clock::time_point due;
};
struct SubjectWaiter {
	Reply reply;
	std::int64_t after = 0;
	Clock::time_point due;
};
struct Session {
	std::string id, key;
	std::int64_t opened = 0; // epoch ミリ秒。これより前のログインには、証明を出さない
	std::int64_t generation = 0;
	Clock::time_point seen{};
	std::optional<Waiter> waiter{};
	Clock::time_point subject_seen{}; // 最後に失効を聞きに来たか、見張りを始めた時刻
	std::optional<SubjectWaiter> subject_waiter{};
};

} // namespace

// Ct carries this per-request proof between verify and handle. Only a service
// command (no subject) can use it. It never grants a user authorization.
struct ServiceChannel {
	delegation::Authority::Peer peer;
	bool operator()(celeritas::SubjectUse) const noexcept { return false; }
};

struct ServiceLink::Impl {
	delegation::Authority* authority;
	io::Database& db;
	app::SessionStore& store;
	const app::Config& config;
	const ServiceCommands commands;
	const LinkLimits limits;
	std::string key_sha256{};
	portus::ServiceTrust trust{own_service};

	std::mutex mutex{};
	ServiceBook book{};                                       // mutex
	// 受付時点より後に更新された登録で、確認済みの要求に別世代の資格を与えない。
	std::map<std::string, Clock::time_point, std::less<>> registered_since{}; // mutex
	Clock::time_point read_at{};                              // mutex。最後に DB を読めた時刻
	std::map<std::string, Session, std::less<>> sessions{};   // mutex。サービス → 今のセッション
	SubjectLedger subjects;                                   // mutex
	Clock::time_point subjects_at = Clock::now();             // mutex。最後に、見張りを全部確かめられた時刻
	bool stopping = false;                                    // mutex。真なら、変化を待たせずに答える
	std::unique_ptr<celeritas::Node> node{};
	app::WorkPool subject_pool{subject_threads};
	app::WorkPool pool{command_threads}; // 接続を受ける糸と分け、長い操作が、ほかのサービスのセッションを待たせないようにする
	std::jthread ticker{}, watcher{}; // 最後に作り、最初に止める

	Impl(const app::AuthDeps& deps, const app::ProjectDispatcher& dispatcher, LinkLimits link_limits, std::string local_name, delegation::Authority* grants)
	    : authority(grants), db(deps.db), store(deps.sessions), config(deps.config), commands(deps, dispatcher), limits(link_limits), subjects(link_limits.watches) {
		if (deps.projects == nullptr || deps.external == nullptr) throw std::logic_error("service link: projects and external are required");
		if (!config.service_link || !config.paseto) throw std::runtime_error("service link: the key and the PASETO keys are required");
		auto options = endpoint(config, static_cast<std::uint16_t>(config.service_link->port.value_or(0)));
		options.local_name = std::move(local_name);
		key_sha256 = portus::tls_key_sha256(options.identity.certificate_pem).value();
		options.peer_check = [this](const celeritas::PeerKey& key) { return trust.service_for_key(key.sha256); };
		options.verify = [this](const celeritas::Credentials& credentials) { return verify(credentials); };
		add(options, Operation::open_session, [this](const Request& request, const Reply& reply) { open(request, reply); });
		add(options, Operation::issue_service_auth, [this](const Request& request, const Reply& reply) { issue(request, reply); });
		add(options, Operation::wait_register, [this](const Request& request, const Reply& reply) { wait(request, reply); });
		add(options, command_operation, [this](const Request& request, const Reply& reply) { command(request, reply); });
		add(options, issue_subject, [this](const Request& request, const Reply& reply) { prove(request, reply); });
		add(options, check_subject, [this](const Request& request, const Reply& reply) { check(request, reply); });
		add(options, wait_subject, [this](const Request& request, const Reply& reply) { wait_revoked(request, reply); });
		add(options, end_subject, [this](const Request& request, const Reply& reply) { end_login(request, reply); });
		options.log = [](const std::string& line) { core::log::warn("[service-link] " + line); };
		reload();
		node = listening(std::move(options));
		ticker = std::jthread([this](const std::stop_token& stop) {
			repeat(stop, "the register", [this] {
				if (reload()) node->recheck_peers();
			});
		});
		watcher = std::jthread([this](const std::stop_token& stop) {
			repeat(stop, "the logins", [this] { look(); });
		});
	}
	~Impl() {
		for (auto* thread : {&ticker, &watcher}) thread->request_stop();
		for (auto* thread : {&ticker, &watcher}) {
			if (thread->joinable()) thread->join();
		}
		// 変化を待っている要求が残っていると、Node は止まるのを上限まで待つ。
		{
			const std::lock_guard lock(mutex);
			stopping = true;
		}
		settle();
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
		celeritas::Caller caller{.service = c.connected_service};
		if (authority && c.route == celeritas::Route::Remote && authority->sender(c.connected_service) &&
		    c.operation == static_cast<std::uint16_t>(command_operation)) {
			try {
				caller.authorize = ServiceChannel{authority->authenticate(c)};
			} catch (const std::exception&) {
				// Leave the business channel unavailable. Ordinary commands keep their own checks.
			}
		}
		return caller;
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
		Session session{.id = app::random_uuid(), .key = key, .opened = core::now_ms(), .seen = Clock::now()};
		std::optional<SubjectWaiter> replaced_subject;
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
			replaced_subject = std::exchange(slot.subject_waiter, std::nullopt);
			slot = std::move(session);
			subjects.end_service(service);
		}
		if (replaced) refuse(replaced->reply, closed);
		if (replaced_subject) refuse(replaced_subject->reply, closed);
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
			if (!changed && stopping) changed = Json::object();
			if (!changed) session.waiter = Waiter{reply, params[1], request.received_at + limits.hold};
		}
		if (replaced) replaced->reply.finish(encoded(Json::object()));
		if (changed) reply.finish(encoded(*changed));
	}

	void command(const Request& request, const Reply& reply) {
		CommandCaller caller;
		{
			const std::lock_guard lock(mutex);
			const auto& found = known(request.caller.service);
			const auto since = registered_since.find(request.caller.service);
			if (since == registered_since.end() || request.received_at <= since->second) throw closed;
			caller = {found.project_key, found.client_id, found.generation};
		}
		auto asked = command_request(request.params);
		if (authority && asked.module == "delegation") {
			const auto* channel = request.caller.authorize.target<ServiceChannel>();
			if (!channel) throw Refused{Code::forbidden, "No authenticated delegation channel"};
			pool.post([this, reply, peer = channel->peer, asked = std::move(asked), caller = std::move(caller)] {
				try {
					if (!app::is_current_project_credential(db, caller.client_id, caller.project_key, caller.generation))
						throw app::AppError(401, "Expired project");
					auto result = authority->transport(peer, asked.action, asked.payload);
					if (!peer.live()) throw app::AppError(401, "Closed channel");
					reply.finish(encoded(Json::object({{"result", result.dump()}})));
				} catch (const std::exception&) {
					refuse(reply, {Code::forbidden, "Delegation refused"});
				}
			});
			return;
		}
		pool.post([this, reply, caller = std::move(caller), asked = std::move(asked)] {
			const auto outcome = commands.run(caller, asked);
			if (outcome.ok()) {
				reply.finish(encoded(Json::object({{"result", outcome.result}})));
			} else {
				reply.refuse({.code = number(Code::command_failed), .retryable = outcome.retryable, .message = outcome.message,
				              .diagnostics = diagnosis(outcome.code)});
			}
		});
	}

	// ── 利用者の証明 ──

	/** 利用者について DB や Redis を読む仕事。接続を受ける糸では行わない。 */
	template <class Job>
	void about_user(const Reply& reply, Job job) {
		subject_pool.post([reply, job = std::move(job)] {
			try {
				job();
			} catch (const Refused& refused) {
				refuse(reply, refused);
			} catch (const std::exception&) {
				// 例外の文言には SQL の値が混ざり得るので出さない。
				core::log::error("[service-link] cannot read a login");
				refuse(reply, unreadable);
			}
		});
	}

	void prove(const Request& request, const Reply& reply) {
		about_user(reply, [this, reply, service = request.caller.service, ask = subject_ask(request.params)] { prove_now(service, ask, reply); });
	}
	void prove_now(const std::string& service, const SubjectAsk& ask, const Reply& reply) {
		app::ProjectClaims caller;
		std::string target, key;
		std::int64_t opened_at = 0;
		{
			const std::lock_guard lock(mutex);
			const auto& found = known(service);
			const auto& session = opened(service, ask.session);
			const auto* audience = book.find(ask.audience);
			if (audience == nullptr || !book.may_call(service, ask.audience)) throw Refused{Code::forbidden, "not allowed to call the service"};
			caller = {found.client_id, found.project_key, found.generation};
			target = audience->project_key;
			key = session.key;
			opened_at = session.opened;
		}
		SubjectLogin login{.login = signed_in(caller, ask.proof), .id = {}, .caller = service, .audience = ask.audience, .audience_key = target};
		if (login.login.issued < opened_at) throw no_login;
		login.id = subject_login_id(login.login, ask.audience);
		login.consent = delegated(login.login, target, ask.actions);
		const auto now = core::now_ms();
		const auto lasts = std::min(proof_lasts, login.login.expires - now);
		if (lasts <= 0) throw no_login;
		const app::Json claims{{"kind", proof_kind}, {"sub", login.login.subject}, {"aud", ask.audience}, {"act", service}, {"actions", ask.actions}, {"login", login.id},
		                       {"cnf", app::Json{{"spki", key}}}, {"gen", caller.credential_generation}, {"iat", core::to_iso8601(now)},
		                       {"exp", core::to_iso8601(now + lasts)}, {"jti", app::random_uuid()}};
		{
			const std::lock_guard lock(mutex);
			opened(service, ask.session);
			const auto consent = login.consent;
			const auto kept = subjects.keep(std::move(login));
			kept->revoked |= kept->consent != consent; // 相手への同意を変えた
			if (kept->revoked) throw no_login;
			kept->actions.insert(ask.actions.begin(), ask.actions.end());
			kept->mark.clear();
		}
		reply.finish(encoded(Json::object({{"token", core::paseto::sign(*config.paseto, claims)}, {"expiresInMs", lasts}})));
	}
	app::service::SessionLogin signed_in(const app::ProjectClaims& caller, const app::Json& proof) {
		auto deps = user_deps();
		try {
			return app::service::session_login(deps, caller, proof);
		} catch (const app::AppError& error) {
			if (!denies(error)) throw;
			if (error.status() == 400) throw Refused{Code::invalid_argument, "bad params"};
			if (error.status() == 429) throw Refused{Code::busy, "too many requests for the user", true};
			throw no_login;
		}
	}
	std::string delegated(const app::service::SessionLogin& login, const std::string& target, const std::set<std::string>& actions) {
		auto deps = user_deps();
		try {
			return app::service::session_delegation(deps, login, target, actions);
		} catch (const app::AppError& error) {
			if (!denies(error)) throw;
			if (error.status() == 401) throw no_login;
			throw Refused{Code::subject_forbidden, "the operations are not delegated"};
		}
	}
	app::AuthDeps user_deps() const { return {db, store, config}; }

	void check(const Request& request, const Reply& reply) {
		if (request.params.members().size() != 2) throw Refused{Code::invalid_argument, "bad params"};
		about_user(reply, [this, reply, service = request.caller.service, session = text(request.params, "session", max_text), token = text(request.params, "token", max_proof)] {
			const auto watch = accept(service, session, token);
			auto answer = Json::object({{"valid", watch.has_value()}});
			if (watch) answer.set("watch", *watch);
			reply.finish(encoded(answer));
		});
	}
	/** 証明を確かめ直し、見張りに入れて、その番号を返す。受けてよくなければ空。 */
	std::optional<std::int64_t> accept(const std::string& service, const std::string& session, const std::string& token) {
		app::Json claims;
		try {
			claims = core::paseto::verify(*config.paseto, token, service, core::now_ms());
		} catch (const core::paseto::PasetoError&) {
			claims = nullptr;
		}
		SubjectLoginPtr login;
		std::set<std::string> actions;
		{
			const std::lock_guard lock(mutex);
			known(service);
			opened(service, session);
			if (!claims.is_object() || claims.value("kind", app::Json()) != proof_kind) return std::nullopt;
			// 控えにあるのは、呼ぶ側の今のセッションで出したものだけ。鍵と世代は、セッションが変わらなければ同じ。
			login = subjects.find(claims.at("act").get<std::string>(), claims.at("login").get<std::string>());
			if (!login || !book.may_call(login->caller, service)) return std::nullopt;
			actions = login->actions;
		}
		const bool stands = still_stands(*login, actions) && !app::service::signed_out(store.redis(), {&login->login}).front();
		const std::lock_guard lock(mutex);
		auto& current = opened(service, session);
		login->revoked |= !stands;
		if (login->revoked) return std::nullopt;
		if (!subjects.watching(service)) current.subject_seen = Clock::now();
		const auto watch = subjects.watch(service, login);
		if (!watch) throw Refused{Code::busy, "too many logins are watched", true};
		return watch;
	}
	/** 今も委ねられているか。変わらない項目だけを読むので、mutex は要らない。 */
	bool still_stands(const SubjectLogin& login, const std::set<std::string>& actions) {
		auto deps = user_deps();
		try {
			return app::service::session_delegation(deps, login.login, login.audience_key, actions) == login.consent;
		} catch (const app::AppError& error) {
			if (!denies(error)) throw;
			return false;
		}
	}

	void wait_revoked(const Request& request, const Reply& reply) {
		const auto& service = request.caller.service;
		const auto ask = subject_wait(request.params);
		std::optional<SubjectWaiter> replaced;
		std::optional<Revocations> news;
		bool answered = true;
		{
			const std::lock_guard lock(mutex);
			known(service);
			auto& session = opened(service, ask.session);
			if (logins_stale()) throw unreadable;
			news = subjects.read(service, ask.after);
			if (!news) throw Refused{Code::invalid_argument, "after was never sent"};
			subjects.release(service, ask.release);
			session.subject_seen = Clock::now();
			replaced = std::exchange(session.subject_waiter, std::nullopt);
			answered = !news->logins.empty() || stopping;
			if (!answered) session.subject_waiter = SubjectWaiter{reply, ask.after, request.received_at + limits.hold};
		}
		if (replaced) replaced->reply.finish(encoded(revocations({replaced->after, {}})));
		if (answered) reply.finish(encoded(revocations(*news)));
	}

	void end_login(const Request& request, const Reply& reply) {
		const auto& service = request.caller.service;
		const auto params = texts(request.params, {"session", "sessionBinding"});
		{
			const std::lock_guard lock(mutex);
			known(service);
			opened(service, params[0]);
			subjects.end_login(service, params[1]);
		}
		reply.finish(encoded(Json::object()));
		settle();
	}

	/** 見張っているログインを読み直す。前に確かめたときから何も変わっていないものは、まとめて読むだけで済ませる。 */
	void look() {
		struct Seen {
			SubjectLoginPtr login;
			std::set<std::string> actions;
			std::string mark, definitions;
			bool revoked = false;
		};
		const auto asked = Clock::now();
		std::vector<Seen> seen;
		{
			const std::lock_guard lock(mutex);
			for (auto& login : subjects.watched()) {
				const auto *caller = book.find(login->caller), *audience = book.find(login->audience);
				if (caller == nullptr || audience == nullptr) continue; // セッションごと終わる
				seen.push_back({login, login->actions, login->mark, caller->definition + audience->definition});
			}
		}
		if (!seen.empty()) {
			std::vector<const app::service::SessionLogin*> logins;
			std::set<std::string> users;
			for (const auto& one : seen) {
				logins.push_back(&one.login->login);
				users.insert(one.login->login.user);
			}
			const auto ended = app::service::signed_out(store.redis(), logins);
			const auto marks = app::service::standing_marks(db, {users.begin(), users.end()});
			for (std::size_t i = 0; i < seen.size(); ++i) {
				auto& one = seen[i];
				const auto user = marks.find(one.login->login.user);
				one.revoked = ended[i] || user == marks.end();
				if (one.revoked) continue;
				const auto mark = user->second + one.definitions;
				if (mark == one.mark) continue;
				try {
					one.revoked = !still_stands(*one.login, one.actions);
				} catch (const io::DbError&) {
					throw;
				} catch (const std::exception&) {
					// この人の記録だけが読めない。ほかの人の失効まで止めないように、この人だけを終わらせる。
					core::log::error("[service-link] a login cannot be checked");
					one.revoked = true;
				}
				one.mark = mark;
			}
		}
		const std::lock_guard lock(mutex);
		subjects_at = asked;
		for (const auto& one : seen) {
			one.login->revoked |= one.revoked;
			if (one.login->actions.size() == one.actions.size()) one.login->mark = one.mark; // 増えていれば、次に確かめ直す
		}
	}
	/** 見張りを長く確かめられていないか。mutex の中で呼ぶ。 */
	bool logins_stale() const { return Clock::now() - subjects_at > limits.stale; }

	/** 今の登録。mutex の中で呼ぶ。DB をしばらく読めていなければ、古い登録で答えない。 */
	const LinkedService& known(const std::string& service) {
		if (Clock::now() - read_at > limits.stale) throw unavailable;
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
	static constexpr Refused unreadable{Code::unavailable, "the logins cannot be read now", true};
	static constexpr Refused no_login{Code::subject_unauthenticated, "the login is not accepted"};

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
		auto registration = next.own(config.paseto->verify_keys);
		decltype(registered_since) starts;
		for (const auto& peer : registration.peers) starts.try_emplace(peer.service);
		const std::lock_guard lock(mutex);
		if (!trust.replace(std::move(registration))) throw std::runtime_error("the register is inconsistent");
		const auto changed = Clock::now();
		for (auto& [name, since] : starts) {
			const auto old = registered_since.find(name);
			const auto* before = book.find(name);
			const auto* after = next.find(name);
			since = old != registered_since.end() && before && after && *before == *after ? old->second : changed;
		}
		registered_since.swap(starts);
		book = std::move(next);
		return true;
	}

	/** 決めた間隔で read を呼び、分かったことを知らせる。what は、読めないときの記録に使う名前。 */
	template <class Read>
	void repeat(const std::stop_token& stop, const std::string& what, Read read) {
		std::mutex idle;
		std::condition_variable_any wake;
		bool failing = false;
		while (true) {
			{
				std::unique_lock lock(idle);
				wake.wait_for(lock, stop, limits.look, [] { return false; });
			}
			if (stop.stop_requested()) return;
			try {
				read();
				if (std::exchange(failing, false)) core::log::info("[service-link] " + what + " can be read again");
			} catch (const std::exception&) {
				// 例外の文言には SQL の値が混ざり得るので出さない。
				if (!std::exchange(failing, true)) core::log::error("[service-link] cannot read " + what);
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
			const bool stale = now - read_at > limits.stale;
			std::erase_if(sessions, [&](auto& entry) {
				auto& [service, session] = entry;
				const auto* caller = book.find(service);
				auto& waiter = session.waiter;
				auto& subject = session.subject_waiter;
				const bool ended = caller == nullptr || caller->generation != session.generation || std::ranges::find(caller->keys, session.key) == caller->keys.end() ||
				                   (waiter ? !waiter->reply.open() : now - session.seen > limits.silence) ||
				                   (subject ? !subject->reply.open() : subjects.watching(service) && now - session.subject_seen > limits.silence);
				if (!ended) return false;
				if (waiter) answers.push_back({waiter->reply, {}, closed});
				if (subject) answers.push_back({subject->reply, {}, closed});
				subjects.end_service(service);
				return true;
			});
			for (const auto& login : subjects.watched()) login->revoked |= !book.may_call(login->caller, login->audience);
			subjects.settle();
			subjects.prune(core::now_ms(), proof_lasts);
			for (auto& [service, session] : sessions) {
				if (auto& waiter = session.waiter) {
					std::optional<Answer> answer;
					if (stale) {
						answer = Answer{waiter->reply, {}, unavailable};
					} else if (auto changed = change(service, waiter->revision)) {
						answer = Answer{waiter->reply, std::move(changed)};
					} else if (stopping || now >= waiter->due) {
						answer = Answer{waiter->reply, Json::object()};
					}
					if (answer) {
						answers.push_back(*std::move(answer));
						waiter.reset();
						session.seen = now;
					}
				}
				if (auto& waiter = session.subject_waiter) {
					const auto news = subjects.read(service, waiter->after);
					if (logins_stale()) {
						answers.push_back({waiter->reply, {}, unreadable});
					} else if (!news->logins.empty() || stopping || now >= waiter->due) {
						answers.push_back({waiter->reply, revocations(*news)});
					} else {
						continue;
					}
					waiter.reset();
					session.subject_seen = now;
				}
			}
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

ServiceLink::ServiceLink(const app::AuthDeps& deps, const app::ProjectDispatcher& dispatcher, LinkLimits limits, std::string local_name, delegation::Authority* authority)
    : impl_(std::make_unique<Impl>(deps, dispatcher, limits, std::move(local_name), authority)) {}
ServiceLink::~ServiceLink() = default;
std::uint16_t ServiceLink::remote_port() const { return impl_->node->remote_port(); }
const std::string& ServiceLink::key_sha256() const { return impl_->key_sha256; }

std::string try_service_link(const app::Config& config) {
	auto options = endpoint(config, 0);
	options.local_name = std::string(own_service) + "-check";
	options.peer_check = [](const celeritas::PeerKey&) { return std::nullopt; };
	listening(std::move(options))->stop();
	return config.service_link->port ? "this machine and " + listen_address(config) + " (port " + std::to_string(*config.service_link->port) + " is not tried)" : "this machine";
}

} // namespace cr::wire

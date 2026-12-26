// Domain: service-link
// @spec サービス間の接続の API / service-link.command
#include "wire/service_commands.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "app/identity.hpp"
#include "app/service.hpp"
#include "core/log.hpp"
#include "lapilli/json.hpp"
#include "lapilli/url.hpp"

namespace cr::wire {

namespace {

using app::AppError;
using app::Json;

constexpr std::size_t max_result = 1'000'000; // 1 つの frame (1 MiB) に、ほかの項目と一緒に収まる大きさ

/** サービスの資格で呼べる /api/identity の口。どれも、登録の service_scopes を identity::route が確かめる。 */
constexpr std::array<std::string_view, 4> identity_reads{"roster", "passkey-export", "face-consents", "face-revocations"};
constexpr std::string_view identity_policy = "face-consent/policy", identity_revoke = "face-consent/revoke";

/** GET の口が query で受ける項目を、文字列の項目だけの object から作る。 */
std::string query_of(const Json& payload) {
	if (!payload.is_object()) throw AppError(400, "payload must be an object");
	std::string out;
	for (const auto& [name, value] : payload.items()) {
		if (!value.is_string()) throw AppError(400, "Missing or invalid field: " + name);
		out += (out.empty() ? "" : "&") + lapilli::url::encode_uri_component(name) + "=" + lapilli::url::encode_uri_component(value.get_ref<const std::string&>());
	}
	return out;
}

/** 失敗の文言。HTTP の口から来る処理は、HTTP と同じく、内部の失敗の文言を出さない。 */
std::string message_of(const std::string& module, const std::exception& error, bool is_development) {
	if (module == "service" || module == "identity") return app::classify_error(error, is_development).message;
	return app::public_project_command_error(module, error);
}

} // namespace

Json ServiceCommands::perform(const CommandCaller& caller, const CommandRequest& request, const Json& payload) const {
	const auto& [module, action, text] = request;
	const auto done = [&](app::HttpReply reply) {
		if (reply.status >= 400) throw std::logic_error("a service command answered with a status");
		return std::move(reply.body);
	};
	// HTTP の口は Bearer で相手を知る。ここで作る token は、このプロセスの外へ出さない。
	const auto bearer = [&] { return "Bearer " + app::generate_project_token(deps_.config, caller.client_id, caller.project_key, caller.generation); };
	auto deps = deps_;
	if (module == "service") return done(app::service::authority(deps, action, payload.dump(), bearer()));
	if (module == "identity") {
		if (action == identity_revoke) return done(app::identity::route(deps, action, payload.dump(), bearer(), {}));
		if (action == identity_policy || std::ranges::find(identity_reads, action) != identity_reads.end()) {
			return done(app::identity::route(deps, action, {}, bearer(), query_of(payload)));
		}
		throw AppError(404, "Unknown command: identity." + action);
	}
	if (!app::is_current_project_credential(deps.db, caller.client_id, caller.project_key, caller.generation)) throw AppError(401, "project session expired or revoked");
	app::ProjectCommandContext context{caller.project_key, deps.db, deps.config, *deps.projects, deps.sessions.redis(), deps.external};
	return dispatcher_.dispatch(context, module, action, payload);
}

CommandOutcome ServiceCommands::run(const CommandCaller& caller, const CommandRequest& request) const noexcept {
	try {
		auto payload = lapilli::json::try_parse(request.payload.empty() ? "{}" : request.payload);
		if (!payload) throw AppError(400, "Invalid JSON");
		if (payload->is_null()) payload = Json::object();
		auto result = lapilli::json::stringify(perform(caller, request, *payload));
		if (result.size() > max_result) throw AppError(413, "The result is too large for this connection");
		return {.result = std::move(result), .code = {}};
	} catch (const std::exception& error) {
		auto failure = app::classify_project_failure(error);
		// 例外の文言には、SQL の値や利用者の入力が混ざり得るので記録しない。
		if (failure.code == "internal" || failure.code == "unavailable") core::log::error("[service-link] " + request.module + "." + request.action + " failed: " + failure.code);
		return {.result = {}, .code = std::move(failure.code), .message = message_of(request.module, error, deps_.config.is_development), .retryable = failure.retryable};
	}
}

} // namespace cr::wire

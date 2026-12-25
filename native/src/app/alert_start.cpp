// Domain: login-notification
// @implements SPEC-LOGIN-ALERT
#include "app/alert_start.hpp"

#include <utility>

#include "app/chain_service.hpp"
#include "app/command_util.hpp"
#include "app/dispatch.hpp"
#include "core/steps.hpp"
#include "lapilli/crypto.hpp"

namespace cr::app::notify {

namespace {

// 台帳の番号。記録に残るので、使い回さない。
constexpr std::uint16_t start_operation = 0x1101;
constexpr std::int64_t start_timeout_ms = 90'000, start_retain_ms = 600'000; // 保持は、確認番号の期限と同じ

std::string requested_channel(const Json& payload) {
	const auto* requested = cmd::field(payload, "channel");
	if (payload.size() != 1 || requested == nullptr || *requested != "discord") throw AppError(400, "channel must be discord");
	return requested->get<std::string>();
}

/** 1 回の「宛先を足して番号を送る」。 */
class AlertStart {
public:
	AlertStart(io::Database& db, Notifier n, std::string user_id, std::string channel)
	    : db_(db), n_(std::move(n)), user_id_(std::move(user_id)), channel_(std::move(channel)) {}

	Json run(core::Steps& steps) const {
		const auto id = random_uuid();
		const auto code = verification_code();
		core::StepSequence stages(steps, steps.root(), {"target", "dm", "activate"});
		stages.next();
		const auto address = add_target(id, stages);
		try {
			stages.next(std::nullopt, core::StepEffect::committed);
			send_code(address, code, steps, stages);
			stages.next(std::nullopt, core::StepEffect::committed);
		} catch (const std::exception&) {
			// 届かない宛先を「設定済み」に見せない。
			db_.query("UPDATE login_alert_targets SET removed_at = now() WHERE id = $1 AND removed_at IS NULL", {id});
			throw;
		}
		activate(id, code, stages);
		return Json{{"sent", true}};
	}

private:
	/** 前の宛先を外して行を作り、宛先を返す。 */
	[[nodiscard]] std::string add_target(const std::string& id, core::StepSequence& stages) const {
		core::StepFailure failure{"database-failed", true};
		std::string address;
		try {
			db_.transaction([&](io::Database& tx) {
				const auto user = tx.query("SELECT discord_id FROM users WHERE id = $1 FOR UPDATE", {user_id_});
				if (user.empty()) throw AppError(401, "User not found");
				address = user.rows.front()[0].value_or("");
				if (address.empty()) {
					failure = {"not-linked"};
					throw AppError(409, "Link your Discord account first");
				}
				const auto rows = tx.query("SELECT id, verified_at, address FROM login_alert_targets WHERE user_id = $1 AND channel = $2 AND removed_at IS NULL FOR UPDATE",
				                           {user_id_, channel_});
				if (!rows.empty()) {
					const auto& r = rows.rows.front();
					if (r[1] && r[2] == address) {
						failure = {"already-active"};
						throw AppError(409, "This notification target is already active");
					}
					tx.query("UPDATE login_alert_targets SET removed_at = now() WHERE id = $1", {r[0]});
				}
				// 番号の照合に使う値は、相手がこの宛先への送信を受け付けてから書く。
				tx.query("INSERT INTO login_alert_targets(id, user_id, channel, address, verification_expires_at) VALUES ($1, $2, $3, $4, now() + interval '10 minutes')",
				         {id, user_id_, channel_, address});
			});
		} catch (const std::exception&) {
			stages.fail(failure);
			throw;
		}
		return address;
	}

	void send_code(const std::string& address, const std::string& code, core::Steps& steps, core::StepSequence& stages) const {
		core::StepSequence sending(steps, stages.unit(), {"dm-open", "dm-send"});
		std::string message;
		core::StepFailure failure{"unreachable", true};
		try {
			sending.next();
			const auto dm = open_discord_dm(n_.config, n_.fetch, address);
			sending.next(std::nullopt, core::StepEffect::committed);
			post_discord_dm(n_.config, n_.fetch, dm, render_verification(code));
			sending.finish(std::nullopt, core::StepEffect::committed);
			return;
		} catch (const core::StepStopped&) {
			stages.stop(core::StepEffect::none);
			throw;
		} catch (const DeliveryError& e) {
			message = e.what();
			failure = {e.kind, !e.permanent};
		} catch (const std::exception&) {
			message = "The confirmation message could not be delivered";
			failure.effect = core::StepEffect::unknown; // 届いたかもしれない
		}
		sending.fail(failure);
		stages.finish(); // 理由は中の段が持つ
		throw AppError(502, message, "alert_target_unreachable");
	}

	void activate(const std::string& id, const std::string& code, core::StepSequence& stages) const {
		const auto digest = lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(id + ":" + code));
		core::StepFailure failure{"database-failed", true};
		try {
			const auto updated = db_.query("UPDATE login_alert_targets t SET verification_digest = $2 FROM users u WHERE t.id = $1 AND t.user_id = $3 AND u.id = t.user_id "
			                               "AND u.discord_id = t.address AND t.removed_at IS NULL AND t.verified_at IS NULL "
			                               "AND t.verification_expires_at > clock_timestamp() RETURNING t.id",
			                               {id, digest, user_id_});
			if (updated.empty()) {
				failure.kind = "target-changed";
				throw AppError(409, "Notification target changed; start again");
			}
		} catch (const std::exception&) {
			stages.fail(failure);
			throw;
		}
		stages.finish(std::nullopt, core::StepEffect::committed);
	}

	io::Database& db_;
	Notifier n_;
	std::string user_id_, channel_;
};

} // namespace

void register_alert_start(Dispatcher& dispatcher, const Notifier& n) {
	dispatcher.add("login_alert", "start", [n](CommandContext& ctx, const Json& p) {
		return AlertStart(ctx.db, n, ctx.user_id, requested_channel(p)).run(core::silent_steps());
	});
}

void register_alert_chain(chain::Service& chains, const Notifier& n) {
	chain::Definition out;
	out.operation.operation = start_operation;
	out.operation.root_name = "login-alert-start";
	out.operation.timeout_ms = start_timeout_ms;
	out.operation.retain_ms = start_retain_ms;
	out.operation.durable = true;
	out.operation.required_units = 6;
	out.operation.required_depth = 3;
	out.path = "/api/login-alert/start";
	out.module = "login_alert";
	out.action = "start";
	out.prepare = [n](CommandContext& ctx, const Json& fields) {
		return chain::Job{[work = AlertStart(ctx.db, n, ctx.user_id, requested_channel(fields))](core::Steps& steps) { return work.run(steps); }, "login-alert:" + ctx.user_id};
	};
	chains.add(std::move(out));
}

} // namespace cr::app::notify

#include "app/ses.hpp"
#include "app/dispatch.hpp"
#include "lapilli/crypto.hpp"

namespace cr::app {
namespace {
Json start_alert(CommandContext &ctx, const Json &payload, const MailSender &mail) {
	if (!payload.is_object() || payload.size() != 1 || !payload.contains("channel") ||
	    (payload.at("channel") != "google" && payload.at("channel") != "discord"))
		throw AppError(400, "channel must be discord or google");
	if (payload.at("channel") != "google")
		throw AppError(501, "Discord delivery is not available in this server build");

	const auto id = random_uuid();
	const auto code = verification_code();
	const auto digest = lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(id + ":" + code));
	std::string address;
	ctx.db.transaction([&](io::Database &tx) {
		auto user = tx.query("SELECT google_verified_email FROM users WHERE id=$1 FOR UPDATE", {ctx.user_id});
		if (user.empty())
			throw AppError(401, "User not found");
		address = user.rows.front()[0].value_or("");
		if (address.empty())
			throw AppError(409, "Link your Google account first");
		auto rows = tx.query("SELECT id,verified_at,address FROM login_alert_targets WHERE user_id=$1 "
		                     "AND channel='google' AND removed_at IS NULL FOR UPDATE", {ctx.user_id});
		if (!rows.empty()) {
			const auto &r = rows.rows.front();
			if (r[1] && r[2] == address)
				throw AppError(409, "This notification target is already active");
			tx.query("UPDATE login_alert_targets SET removed_at=now() WHERE id=$1", {r[0]});
		}
		// Verification stays disabled until SES acknowledges this exact target.
		tx.query("INSERT INTO login_alert_targets(id,user_id,channel,address,verification_expires_at) "
		         "VALUES($1,$2,'google',$3,now()+interval '10 minutes')", {id, ctx.user_id, address});
	});
	try {
		mail({address, "[Cernere] ログイン通知の確認番号",
		      "Cernere のログイン通知をこの宛先に設定しようとしています。\n\n確認番号: " + code +
		          "\n\nCernere の設定画面にこの番号を入力すると、通知が届くようになります (10 分で無効になります)。"
		          "\n心当たりがなければ、このメッセージは無視してください。"});
	} catch (...) {
		ctx.db.query("UPDATE login_alert_targets SET removed_at=now() WHERE id=$1 AND removed_at IS NULL", {id});
		throw AppError(502, "The confirmation message could not be delivered", "alert_target_unreachable");
	}
	auto updated = ctx.db.query(
	    "UPDATE login_alert_targets t SET verification_digest=$2 FROM users u WHERE t.id=$1 AND t.user_id=$3 "
	    "AND u.id=t.user_id AND u.google_verified_email=t.address AND t.removed_at IS NULL AND t.verified_at IS NULL "
	    "AND t.verification_expires_at>clock_timestamp() RETURNING t.id", {id, digest, ctx.user_id});
	if (updated.empty())
		throw AppError(409, "Notification target changed; start again");
	return Json{{"sent", true}};
}
} // namespace

void register_alert_mail(Dispatcher &dispatcher, const MailSender &mail) {
	if (mail)
		dispatcher.add("login_alert", "start", [mail](CommandContext &ctx, const Json &p) {
			return start_alert(ctx, p, mail);
		});
}
} // namespace cr::app

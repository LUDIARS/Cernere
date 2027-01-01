// Domain: login-notification
// @implements SPEC-LOGIN-ALERT
#pragma once
#include "app/session_store.hpp"

namespace cr::app {
// The event and its deliveries belong to the same transaction as the state change.
// ip はログインの接続元。本人の履歴にだけ出し、知らせ (detail) には入れない。
inline void record_security_event(io::Database &tx, const std::string &user, const std::string &kind, const Json &detail,
                                  const std::optional<std::string> &ip = std::nullopt) {
	const char *severity = (kind == "access.locked" || kind == "recovery.operator" ||
	                       kind == "recovery.requested" || kind == "recovery.completed") ? "critical" :
	                       kind == "session.new" || kind == "access.approved" || kind == "access.requests_pending" ? "normal" : "high";
	auto id = random_uuid();
	tx.query("INSERT INTO security_events(id,user_id,kind,severity,detail,ip) VALUES($1,$2,$3,$4,$5::jsonb,$6)",
	         {id, user, kind, severity, detail.dump(), ip});
	tx.query("INSERT INTO notification_outbox(id,event_id,channel,target_ref) VALUES($1,$2,'relay',$3)",
	         {random_uuid(), id, user});
	tx.query(
	    "INSERT INTO notification_outbox(id,event_id,channel,target_ref) SELECT gen_random_uuid(),$1,channel,address "
	    "FROM login_alert_targets WHERE user_id=$2 AND verified_at IS NOT NULL AND removed_at IS NULL AND channel<>'google'",
	    {id, user});
}
} // namespace cr::app

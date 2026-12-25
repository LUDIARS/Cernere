// Domain: login-notification
// @implements SPEC-LOGIN-ALERT
#pragma once
// ログイン通知の宛先を足し、確認番号を Discord の DM で送る。/auth の操作 (login_alert.start) と、画面のチェーンで同じ仕事を使う。

#include "app/notify.hpp"

namespace cr::app {
class Dispatcher;
}
namespace cr::app::chain {
class Service;
}

namespace cr::app::notify {

/** login_alert.start。 */
void register_alert_start(Dispatcher& dispatcher, const Notifier& n);
/** POST /api/login-alert/start。 */
void register_alert_chain(chain::Service& chains, const Notifier& n);

} // namespace cr::app::notify

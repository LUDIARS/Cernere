#pragma once
#include "app/mfa.hpp"

namespace cr::app {
class Dispatcher;
void register_alert_mail(Dispatcher &dispatcher, const MailSender &mail);
// Empty when SES or its explicit sender is absent. Credential resolution is lazy.
MailSender make_ses_sender(const Config &config);
}

#pragma once
#include "app/ses.hpp"
#include "portus/net.hpp"

namespace cr::test {
// Each test executable supplies its own fetch symbol. No SES or IMDS socket is opened.
using MockFetch = std::function<portus::FetchResponse(const std::string &, const portus::FetchRequest &)>;
extern MockFetch mock_fetch;
void synthetic_env();
app::MailMessage decode_ses(const std::string &url, const portus::FetchRequest &req, const std::string &source);
app::MailSender mock_mail(app::Config &config, std::function<bool(const app::MailMessage &)> accept);
} // namespace cr::test

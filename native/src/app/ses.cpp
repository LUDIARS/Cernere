#include "app/ses.hpp"

#include <algorithm>
#include <regex>
#include <stdexcept>

#include "core/time.hpp"
#include "portus/aws.hpp"
#include "portus/net.hpp"

namespace cr::app {
namespace {
bool visible(std::string_view s) {
	return !s.empty() && std::ranges::all_of(s, [](unsigned char c) { return c >= 33 && c <= 126; });
}

bool mailbox(std::string_view s) {
	const auto at = s.find('@');
	return s.size() <= 254 && visible(s) && at != std::string_view::npos && at > 0 && at + 1 < s.size() &&
	       s.find('@', at + 1) == std::string_view::npos && s.find_first_of(",;<>") == std::string_view::npos;
}

Json utf8(const std::string &data) {
	return Json{{"Charset", "UTF-8"}, {"Data", data}};
}

void deliver(const std::string &region, const std::string &from, const MailMessage &message) {
	if (!mailbox(message.to) || message.subject.empty() || message.subject.size() > 998 ||
	    message.subject.find_first_of("\r\n\0", 0, 3) != std::string::npos ||
	    message.text.empty() || message.text.size() > 65536)
		throw std::invalid_argument("Invalid email");
	const auto host = "email." + region + (region.starts_with("cn-") ? ".amazonaws.com.cn" : ".amazonaws.com");
	const std::string path = "/v2/email/outbound-emails";
	Json simple{{"Subject", utf8(message.subject)}, {"Body", {{"Text", utf8(message.text)}}}};
	Json body{{"FromEmailAddress", from}, {"Destination", {{"ToAddresses", Json::array({message.to})}}},
	          {"Content", {{"Simple", simple}}}};
	const auto creds = portus::resolve_credentials();
	if (!visible(creds.access_key_id) || creds.secret_access_key.empty() ||
	    (!creds.session_token.empty() && !visible(creds.session_token)) ||
	    (creds.expiration_ms && creds.expiration_ms <= core::now_ms()))
		throw std::runtime_error("Unusable SES credentials");

	portus::FetchRequest req;
	req.method = "POST";
	req.timeout_ms = 5000;
	req.max_response_bytes = 65536;
	req.body = body.dump();
	req.headers = portus::sign_request({req.method, host, path, region, "ses", req.body,
	                                    {{"content-type", "application/json"}}}, creds);
	const auto res = portus::fetch("https://" + host + path, req);
	if (res.status != 200)
		throw std::runtime_error("SES rejected delivery");
	const auto result = lapilli::json::try_parse(res.body);
	if (!result || !result->is_object() || !result->contains("MessageId") || !result->at("MessageId").is_string() ||
	    !visible(result->at("MessageId").get_ref<const std::string &>()))
		throw std::runtime_error("Invalid SES acknowledgement");
}
} // namespace

MailSender make_ses_sender(const Config &config) {
	if (!config.aws_ses_enabled || !config.mfa_mail_configured || config.aws_ses_from_email.empty())
		return {};
	static const std::regex region_pattern("[a-z]{2}(-[a-z]+){1,3}-[0-9]{1,2}");
	if (!mailbox(config.aws_ses_from_email) || config.aws_region.size() > 32 ||
	    !std::regex_match(config.aws_region, region_pattern))
		throw core::ConfigError("Invalid AWS_REGION or AWS_SES_FROM_EMAIL");
	return [region = config.aws_region, from = config.aws_ses_from_email](const MailMessage &message) {
		try {
			deliver(region, from, message);
		} catch (...) {
			// Keep provider responses, addresses, credentials and OTPs out of logs and API errors.
			throw std::runtime_error("SES delivery failed");
		}
	};
}
} // namespace cr::app

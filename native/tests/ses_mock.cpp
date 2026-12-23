#include "ses_mock.hpp"
#include "lapilli/text.hpp"
#include "lapilli/crypto.hpp"

#include <cstdlib>
#include <map>

namespace cr::test {
MockFetch mock_fetch;

void synthetic_env() {
	if (setenv("AWS_ACCESS_KEY_ID", "TESTENV", 1) || setenv("AWS_SECRET_ACCESS_KEY", "synthetic", 1) ||
	    setenv("AWS_SESSION_TOKEN", "session-env", 1) || setenv("AWS_PROFILE", "fixture", 1) ||
	    setenv("AWS_SHARED_CREDENTIALS_FILE", "/dev/null", 1))
		throw std::runtime_error("Fixture setup failed");
}

app::MailMessage decode_ses(const std::string &url, const portus::FetchRequest &req, const std::string &source) {
	const auto body = lapilli::json::parse(req.body);
	const auto &simple = body.at("Content").at("Simple");
	const auto &subject = simple.at("Subject");
	const auto &text = simple.at("Body").at("Text");
	const auto &to = body.at("Destination").at("ToAddresses");
	std::map<std::string, std::string> headers(req.headers.begin(), req.headers.end());
	const auto &signature = headers.at("authorization");
	const auto &date = headers.at("x-amz-date");
	const std::string prefix = "AWS4-HMAC-SHA256 Credential=TEST" + source + "/" + date.substr(0, 8) +
	                           "/ap-northeast-1/ses/aws4_request, SignedHeaders=content-type;host;x-amz-content-sha256;"
	                           "x-amz-date;x-amz-security-token, Signature=";
	if (url != "https://email.ap-northeast-1.amazonaws.com/v2/email/outbound-emails" || req.method != "POST" ||
	    req.timeout_ms != 5000 || req.max_response_bytes != 65536 || req.return_redirects || !req.ca_file.empty() ||
	    headers.at("content-type") != "application/json" || date.size() != 16 ||
	    headers.at("x-amz-content-sha256") != lapilli::crypto::sha256_hex(req.body) ||
	    !signature.starts_with(prefix) || signature.size() != prefix.size() + 64 ||
	    headers.at("x-amz-security-token") != "session-" + lapilli::text::ascii_lower(source) ||
	    body.at("FromEmailAddress") != "from@example.test" || body.size() != 3 || !to.is_array() || to.size() != 1 ||
	    body.at("Destination").size() != 1 || subject.at("Charset") != "UTF-8" || text.at("Charset") != "UTF-8")
		throw std::runtime_error("Unexpected SES request");
	return {to.at(0).get<std::string>(), subject.at("Data").get<std::string>(), text.at("Data").get<std::string>()};
}

app::MailSender mock_mail(app::Config &config, std::function<bool(const app::MailMessage &)> accept) {
	synthetic_env();
	config.aws_ses_enabled = config.mfa_mail_configured = true;
	config.aws_ses_from_email = "from@example.test";
	mock_fetch = [accept = std::move(accept)](const std::string &url, const portus::FetchRequest &req) {
		if (!accept(decode_ses(url, req, "ENV")))
			return portus::FetchResponse{429, {}, R"({"message":"synthetic provider failure"})"};
		return portus::FetchResponse{200, {}, R"({"MessageId":"accepted"})"};
	};
	return app::make_ses_sender(config);
}
} // namespace cr::test

portus::FetchResponse portus::fetch(const std::string &url, const FetchRequest &req) {
	if (!cr::test::mock_fetch)
		throw std::runtime_error("Unexpected fetch");
	return cr::test::mock_fetch(url, req);
}

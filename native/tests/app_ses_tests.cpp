#include "ses_mock.hpp"
#include "lapilli/test/check.hpp"

#include <cstdlib>
#include <map>
#include <unistd.h>

using namespace cr;

namespace {
using Env = std::map<std::string, std::string>;
app::Config settings(Env values) {
	values.emplace("JWT_SECRET", "fixture");
	return app::load_config([&](const std::string &key) -> std::optional<std::string> {
		const auto it = values.find(key);
		if (it == values.end())
			return std::nullopt;
		return it->second;
	});
}

struct Profile {
	char path[64] = "/tmp/cr-ses-XXXXXX";
	Profile() {
		int fd = mkstemp(path);
		if (fd < 0)
			throw std::runtime_error("Cannot create fixture");
		constexpr std::string_view data =
		    "[default]\naws_access_key_id=WRONG\naws_secret_access_key=unused\n"
		    "[fixture]\naws_access_key_id=TESTFILE\naws_secret_access_key=synthetic\naws_session_token=session-file\n";
		auto n = write(fd, data.data(), data.size());
		close(fd);
		if (n != static_cast<ssize_t>(data.size()) || setenv("AWS_SHARED_CREDENTIALS_FILE", path, 1)) {
			unlink(path);
			throw std::runtime_error("Cannot initialize fixture");
		}
	}
	~Profile() { unlink(path); }
};
} // namespace

LAPILLI_TEST("SES: explicit enablement, sender and fixed regional HTTPS endpoint") {
	LAPILLI_CHECK(!app::make_ses_sender(settings({})));
	LAPILLI_CHECK(!app::make_ses_sender(settings({{"AWS_SES_ENABLED", "true"}})));
	LAPILLI_CHECK(!app::make_ses_sender(settings({{"AWS_SES_FROM_EMAIL", "from@example.test"},
	                                             {"CERNERE_SMTP_HOST", "localhost"}, {"CERNERE_MAIL_FROM", "x@y.test"}})));
	Env env{{"AWS_SES_ENABLED", "true"}, {"AWS_SES_FROM_EMAIL", "from@example.test"}};
	env["AWS_REGION"] = "invalid.example.test";
	LAPILLI_CHECK_THROWS_AS(app::make_ses_sender(settings(env)), core::ConfigError);
	env.erase("AWS_REGION");
	env["AWS_SES_FROM_EMAIL"] = "a@example.test\rb@example.test";
	LAPILLI_CHECK_THROWS_AS(app::make_ses_sender(settings(env)), core::ConfigError);
}

LAPILLI_TEST("SES: isolated Portus credential chain, signed request and delivery failures") {
	const auto *mode = std::getenv("CR_SES_FIXTURE");
	const std::string scenario = mode ? mode : "ENV";
	test::synthetic_env();
	std::optional<Profile> profile;
	if (scenario == "ENV" || scenario == "FILE")
		profile.emplace();
	if (scenario != "ENV") {
		LAPILLI_CHECK(!unsetenv("AWS_ACCESS_KEY_ID") && !unsetenv("AWS_SECRET_ACCESS_KEY") && !unsetenv("AWS_SESSION_TOKEN"));
	}
	int metadata = 0, deliveries = 0;
	portus::FetchResponse reply{200, {}, R"({"MessageId":"ok"})"};
	const app::MailMessage message{"to@example.test", "認証", "本文\nテスト"};
	auto sender = app::make_ses_sender(settings({{"AWS_SES_ENABLED", "true"}, {"AWS_SES_FROM_EMAIL", "from@example.test"}}));
	LAPILLI_CHECK(sender);
	test::mock_fetch = [&](const std::string &url, const portus::FetchRequest &req) -> portus::FetchResponse {
		const std::string base = "http://169.254.169.254/latest/";
		if (url.starts_with(base)) {
			++metadata;
			std::map<std::string, std::string> headers(req.headers.begin(), req.headers.end());
			if (req.timeout_ms != 1000 || req.return_redirects)
				throw std::runtime_error("Metadata policy");
			if (metadata == 1 && url == base + "api/token" && req.method == "PUT" &&
			    headers.at("X-aws-ec2-metadata-token-ttl-seconds") == "21600")
				return {scenario == "NONE" ? 403 : 200, {}, "fixture-token"};
			if (req.method != "GET" || headers.at("X-aws-ec2-metadata-token") != "fixture-token")
				throw std::runtime_error("Metadata token required");
			const auto roles = base + "meta-data/iam/security-credentials/";
			if (metadata == 2 && url == roles)
				return {200, {}, "fixture-role\n"};
			if (metadata == 3 && url == roles + "fixture-role") {
				app::Json data{{"AccessKeyId", "TESTIMDS"}, {"SecretAccessKey", "synthetic"}, {"Token", "session-imds"},
				          {"Expiration", scenario == "EXPIRED" ? "2000-01-01T00:00:00Z" : "2099-01-01T00:00:00Z"}};
				return {200, {}, data.dump()};
			}
			throw std::runtime_error("Unexpected metadata request");
		}
		++deliveries;
		auto decoded = test::decode_ses(url, req, scenario);
		if (decoded.subject != message.subject || decoded.text != message.text || decoded.to != message.to)
			throw std::runtime_error("Message changed");
		if (!reply.status)
			throw portus::FetchError("synthetic transport detail");
		return reply;
	};
	auto fails = [&](const app::MailMessage &mail) {
		try {
			sender(mail);
		} catch (const std::runtime_error &error) {
			return std::string_view(error.what()) == "SES delivery failed";
		}
		return false;
	};
	LAPILLI_CHECK(fails({"a@b.test,c@d.test", "title", "body"}) && fails({message.to, "a\nb", "body"}));
	LAPILLI_CHECK(metadata == 0 && deliveries == 0);
	if (scenario == "NONE" || scenario == "EXPIRED") {
		LAPILLI_CHECK(fails(message) && deliveries == 0 && metadata == (scenario == "NONE" ? 1 : 3));
	} else {
		sender(message);
		LAPILLI_CHECK(deliveries == 1 && metadata == (scenario == "IMDS" ? 3 : 0));
		for (int status : {0, 301, 403, 429, 500, 200}) {
			reply = {status, {}, R"({"message":"synthetic provider detail"})"};
			LAPILLI_CHECK(fails(message));
		}
		LAPILLI_CHECK(deliveries == 7 && metadata == (scenario == "IMDS" ? 3 : 0));
	}
	test::mock_fetch = {};
}

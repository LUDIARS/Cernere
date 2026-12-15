#pragma once
#include "app/auth_http.hpp"
#include "app/mfa.hpp"

namespace cr::app::composite {
struct Reply {
	std::vector<Json> messages;
	int close = 0;
	std::string reason;
};
Json public_action(MfaDeps &, bool send, const Json &input, const std::optional<std::string> &project,
                   const AuthRequestCtx &ctx);
bool valid_ticket(AuthDeps &, const std::string &ticket);
Reply process(AuthDeps &, const MailSender &, const std::string &ticket, const std::optional<std::string> &message);
Json verify(MfaDeps &, const Json &input, const Json &binding, const std::optional<std::string> &project,
            const AuthRequestCtx &ctx);
Json send_code(MfaDeps &, const Json &input, const std::optional<std::string> &project);
Json normalize(const Json &fingerprint);
std::string device_hash(const Json &normalized);
std::string label(const Json &fingerprint);
} // namespace cr::app::composite

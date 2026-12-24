#pragma once
#include "app/auth_http.hpp"
#include "app/mfa.hpp"

namespace cr::app::composite {
struct Reply {
	std::vector<Json> messages;
	int close = 0;
	std::string reason;
};
Json public_action(MfaDeps &, const Json &input, const std::optional<std::string> &project,
                   const AuthRequestCtx &ctx);
bool valid_ticket(AuthDeps &, const std::string &ticket);
Reply process(AuthDeps &, const std::string &ticket, const std::optional<std::string> &message);
Json verify(MfaDeps &, const Json &input, const Json &binding, const std::optional<std::string> &project,
            const AuthRequestCtx &ctx);
Json normalize(const Json &fingerprint);
std::string device_hash(const Json &normalized);
} // namespace cr::app::composite

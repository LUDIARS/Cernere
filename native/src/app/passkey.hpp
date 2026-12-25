// Domain: authentication
// @implements SPEC-PASSKEY-CONTINUE
// @implements SPEC-PASSKEY-ONBOARDING
#pragma once
#include "app/auth_http.hpp"
namespace cr::app::chain {
class Service;
}
namespace cr::app {
struct ActionTarget {
	std::string user, binding, action, resource;
};
std::string http_action_binding(const std::string &token);
Json issue_action_proof(io::Redis &, const ActionTarget &, int seconds = 300);
void consume_action_proof(io::Redis &, const std::string &proof, const ActionTarget &);
/** POST /api/passkey-signup/finish: 登録リンク (V.O.B) からの新規登録。ログイン前の人が使う。 */
void register_signup_chain(chain::Service &, const AuthDeps &);
HttpReply passkey_route(AuthDeps &, const std::string &path, const std::string &body, const std::string &header,
                        const AuthRequestCtx &);
} // namespace cr::app

// Domain: authorization
// @spec サービス初回ログイン時の権限確認 (同意) 設計 / 4. 判定の関門 / 4.2 経路ごとの扱い
#pragma once
#include "app/auth_http.hpp"
#include "app/dispatch.hpp"

namespace cr::app {
void register_consent(Dispatcher &);
// A blocked service login returns the consent_required body. Callers must not issue a code then.
// continuation null = the default of the channel, {"kind":"none"} = nowhere to return to.
std::optional<Json> service_consent_gate(AuthDeps &, const Json &auth_user, const Json &binding,
                                         const std::string &channel, const Json &continuation, bool deliver = true);
HttpReply consent_route(AuthDeps &, const std::string &action, const std::string &body, const std::string &header,
                        const AuthRequestCtx &);
// oidc-consent.ts. `subject` is the federation number (empty while nobody has signed in).
// Display data of the authorize screen, or null while the client's consent_mode is off.
Json oidc_consent_info(io::Database &, const std::string &client, const std::string &subject);
// Saves the decision on approval and returns the scopes the client may receive. `recommended` (the choices of the
// screen) absent = continue with the stored decision; enforce without one is 403 consent_required.
std::vector<std::string> settle_oidc_consent(io::Database &, io::Redis &, const std::string &client,
                                             const std::string &subject, const std::vector<std::string> &scope,
                                             const std::optional<Json> &recommended);
// Drops the scopes the user has denied. Checked again for every token and userinfo.
std::vector<std::string> without_denied_scopes(io::Database &, const std::string &client, const std::string &subject,
                                               const std::vector<std::string> &scope);
} // namespace cr::app

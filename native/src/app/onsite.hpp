// Domain: authentication
// @implements SPEC-MFA-ONSITE
// @implements SPEC-VENUE-REGISTRATION
#pragma once
#include "app/auth_http.hpp"
namespace cr::app {
std::optional<Json> onsite_requirement(const Json &);
std::optional<Json> project_onsite(AuthDeps &, const Json &, const std::string &, const std::string &,
                                   const std::string &, const std::string &, const std::string &);
void commit_onsite(io::Database &, io::Redis &, const Json &, const std::string &);
void purge_venue_challenges(io::Database &);
/** Ed25519 の SPKI の PEM を読み、書き方を揃えて返す。だめなら 400。 */
std::string normalize_ed25519_public_key(const std::string &pem);
HttpReply venue_route(AuthDeps &, const std::string &, const std::string &, const std::string &, const AuthRequestCtx &);
HttpReply kiosk_route(AuthDeps &, const std::string &, const std::string &, const std::string &, const AuthRequestCtx &);
}

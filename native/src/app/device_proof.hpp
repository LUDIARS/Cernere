// Domain: authentication
// @spec 認証フロー一覧 / 7. Discord account link / unlink / 登録したブラウザーからの Composite ログイン
#pragma once
#include "app/auth_http.hpp"

namespace cr::app::device_proof {
std::string tag(const Config &, const AuthRequestCtx &);
void validate_key(const std::string &);
std::string enroll(AuthDeps &, const Json &, const Json &, const std::string &);
Json verify(AuthDeps &, const Json &, const Json &, const std::string &, bool);
} // namespace cr::app::device_proof

// Domain: account-federation
// @spec 2 台目の端末のログインとアカウント連携 (フェデレーション) 設計 / 4. 2 台目の端末のログイン (引き継ぎメニュー)
#pragma once
#include "app/auth_http.hpp"
#include <functional>
namespace cr::app {
Json with_new_device(AuthDeps &, const Json &, const std::function<Json(const Json &)> &);
Json join_new_device(AuthDeps &, io::Database &, const Json &, const std::string &);
HttpReply federation_route(AuthDeps &, const std::string &, const std::string &, const std::string &,
                           const AuthRequestCtx &);
}

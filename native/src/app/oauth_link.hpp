// Domain: authentication
// @spec 認証フロー一覧 / 7. Discord account link / unlink
#pragma once
// GitHub / Google / Discord のアカウント連携 (auth/oauth-link.ts・oauth-state.ts・http/oauth-handler.ts)。
//
// ログインや登録には使わない (パスキーだけ)。対象の利用者と事業者は Redis の記録だけが決め、state は値を持たない。
// HttpOnly の cookie が、始めた browser と callback を結び付ける。事業者の token は保存しない。

#include <string>
#include <string_view>
#include <vector>

#include "app/auth_http.hpp"

namespace cr::app::oauth_link {

/** POST /api/auth/link: 認可の URL を返し、state の cookie を付ける。 */
HttpReply start(AuthDeps& deps, const Json& body, const std::string& auth_header, const AuthRequestCtx& ctx);

/** GET /auth/<provider>/<action> の経路か。 */
bool is_route(std::string_view path);

struct Redirect {
	std::string location;
	std::vector<std::string> cookies;
};
/** 上の経路。失敗も画面へ戻す redirect にする (投げない)。 */
Redirect handle(AuthDeps& deps, std::string_view path, const AuthRequestCtx& ctx);

} // namespace cr::app::oauth_link

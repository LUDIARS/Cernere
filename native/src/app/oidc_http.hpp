// Domain: oidc-provider
// @spec OIDC Provider (Cernere を IdP とする OpenID Connect) / 2. エンドポイント
#pragma once
// OIDC / MCP の HTTP の受け口 (http/oidc-handler.ts)。app/ の外からは使わない。
//
//   外の RP 向け (CORS *): discovery・JWKS・/oidc/{authorize,token,userinfo,register,introspect,revoke,mcp/refresh/challenge}
//   同意の画面向け (CORS は frontend_url + 資格情報): /api/auth/oidc/{request,approve,deny}

#include <optional>
#include <string>

#include "app/http_reply.hpp"
#include "app/oidc.hpp"
#include "app/session_store.hpp"

namespace cr::app::front {

/** この受け口が持つ経路か (OPTIONS は POST の 5 本だけ)。 */
bool is_oidc_path(const Request& request);

/** 1 つの要求に答える。DB・Redis・bcrypt を待つので worker で呼ぶ。例外は投げない。 */
Response handle_oidc(oidc::Provider& provider, SessionStore& sessions, const Request& request);

} // namespace cr::app::front

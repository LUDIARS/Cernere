// Domain: service-connect
// @spec サービスの自動接続
#pragma once
// 同じ親ドメインのサービス (Concordia) を、管理者がそのサービスを開いてログインするだけで登録し、鍵を渡す。
//
//   1. 管理者のブラウザが /connect を開く。初回だけ、つなぐ相手の名前を見て 1 回押す。
//   2. 戻り先は名前から Cernere が組み立てる。ブラウザに渡すのは、60 秒で 1 回だけ使える番号だけ。
//   3. サービスのサーバが、番号と PKCE の元の値を Cernere へ直接送り、登録と鍵の受け取りが済む。
//   4. ログインは /ws/project の operator.*。使うたびに、今も管理者かを照らす。

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "app/auth_http.hpp"
#include "app/dispatch.hpp"
#include "app/project_dispatch.hpp"

namespace cr::app::connect {

/** つなげるサービス。鍵の名前は "<prefix>-<名前から作る 10 字>"。 */
struct Kind {
	std::string_view name;
	std::string_view title;
	std::string_view prefix;
};
/** 知らないサービスなら nullptr。 */
const Kind* find_kind(std::string_view name);

/** Cernere の画面のアドレスから、つなげる相手の親ドメイン。決められなければ空 (自動接続は使えない)。 */
std::string default_domain(std::string_view frontend_url);
/** CERNERE_CONNECT_DOMAIN の形。 */
bool is_domain(std::string_view text);
/** つなげる名前か。小文字の名前だけで、親ドメインの下にあり、Cernere 自身ではないこと。 */
bool is_connectable(const Config& config, std::string_view host);
/** その名前のサービスの登録の鍵。同じ名前なら、いつも同じ。 */
std::string project_key(const Kind& kind, std::string_view host);
/** サービスへ戻すアドレス。answer は既に組み立てた query。 */
std::string return_url(std::string_view host, std::string_view answer);

/** /auth の service_connect.{describe,link,relink,login} (画面から呼ぶ)。 */
void register_commands(Dispatcher& dispatcher);
/** /ws/project の operator.{login,verify,logout}。 */
void register_project_commands(ProjectDispatcher& dispatcher);

/** GET /api/auth/service-connect/about。 */
HttpReply about(const AuthDeps& deps);
/** POST /api/auth/service-connect/redeem。登録 (か鍵の作り直し) をして、鍵を 1 回だけ返す。 */
HttpReply redeem(AuthDeps& deps, const Json& body, const AuthRequestCtx& ctx);

} // namespace cr::app::connect

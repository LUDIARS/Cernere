// Domain: service-link
// @spec サービス間の接続の API / 登録と失効
#pragma once
// サービス間の接続に使う公開鍵と、つないでよい組の登録。/auth の module "service_link" (system admin だけ。変更には
// 操作の確認 (action proof) が要る) と、サーバの上の cernere-admin が使う。効き始めは、受け口が次に台帳を読んだとき (1 秒以内)。

#include <optional>
#include <string>

#include "app/dispatch.hpp"
#include "io/pg.hpp"

namespace cr::app::service_keys {

// 使ってよい人かは、呼ぶ側が確かめておく。入力の誤りは AppError (文に、渡した値は入らない)。

/** 公開鍵を登録する。by は登録した利用者 (サーバの上の運用者なら無し)。{id, fingerprint, expiresAt} を返す。 */
Json register_key(io::Database& db, const std::string& project, const std::string& public_key_pem, const std::optional<std::string>& by);
/** 鍵を失効させる。もう失効していても同じ。その鍵の登録の key を返す。 */
std::string revoke_key(io::Database& db, const std::string& id);
/** from が to を呼んでよいか。逆向きは別に決める。前からある双方向の行は、向きごとの 2 行に分けてから変える。 */
void allow(io::Database& db, const std::string& from, const std::string& to, bool allowed);
/** {keys, pairs}。失効した鍵も載る。 */
Json list(io::Database& db);

void register_commands(Dispatcher& dispatcher);

} // namespace cr::app::service_keys

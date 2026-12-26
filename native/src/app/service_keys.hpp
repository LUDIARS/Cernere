// Domain: service-link
// @spec サービス間の接続の API / 登録と失効
#pragma once
// サービス間の接続に使う公開鍵と、つないでよい組の登録 (/auth の module "service_link"、system admin だけ)。
// 登録・失効・組の変更には操作の確認 (action proof) が要る。効き始めは、受け口が次に台帳を読んだとき (1 秒以内)。

namespace cr::app {
class Dispatcher;
}

namespace cr::app::service_keys {

void register_commands(Dispatcher& dispatcher);

} // namespace cr::app::service_keys

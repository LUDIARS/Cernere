// Domain: authentication
// @spec Cernere 設定キー リファレンス / アプリケーション (config.ts)
#pragma once
// 接続元 IP の決定 (server/src/http/client-ip.ts)。CERNERE_TRUSTED_PROXIES に列挙した相手のときだけ
// CF-Connecting-IP を採る。X-Forwarded-For は使わない。

#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace cr::core {

/** "::ffff:1.2.3.4" を素の IPv4 に揃え、IP でなければ nullopt (小文字に揃える)。 */
std::optional<std::string> normalize_ip(std::string_view raw);
/** カンマ区切り。不正な値は std::invalid_argument (起動を止める)。 */
std::set<std::string> read_trusted_proxies(std::string_view raw);
std::optional<std::string> resolve_client_ip(std::string_view peer, std::optional<std::string_view> cf_connecting_ip,
                                             const std::set<std::string>& trusted, bool require_forwarded = false);

/** LISTEN_HOST (http/listen-host.ts)。空なら空集合 (= 全インターフェース)。不正は std::invalid_argument。 */
std::vector<std::string> read_listen_hosts(std::string_view raw);

/** この PC の中 (loopback)、私設の網、tailnet のどれかの 1 つのアドレスか。全部のアドレス (0.0.0.0、::) と、インターネットのアドレスは含まない。 */
bool is_internal_ip(std::string_view ip);

/** rateLimitSubject (http/rate-limit-subject.ts): IPv4 はそのまま、IPv6 は先頭 /64 ("2001:db8:0:1::/64")、無い・IP でなければ "anon"。 */
std::string rate_limit_subject(const std::optional<std::string>& ip);
/** wideRateLimitSubject: IPv4 は /24 ("1.2.3.0/24")、IPv6 は /48。 */
std::string wide_rate_limit_subject(const std::optional<std::string>& ip);

} // namespace cr::core

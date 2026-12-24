// Domain: platform-ops
#pragma once
// 時刻の表現 (JS の Date.now() / toISOString() / Date.parse() と同じ形)。

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace cr::core {

/** Date.now() (UNIX エポックからのミリ秒)。 */
std::int64_t now_ms();
/** new Date(ms).toISOString() — "YYYY-MM-DDTHH:MM:SS.mmmZ"。 */
std::string to_iso8601(std::int64_t ms);
/** toISOString() の形 (と秒の小数なし・"+00:00") を読む。読めなければ nullopt (Date.parse の NaN に当たる)。 */
std::optional<std::int64_t> parse_iso8601(std::string_view text);

} // namespace cr::core

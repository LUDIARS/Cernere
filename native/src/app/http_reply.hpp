// Domain: websocket-transport
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 3. 外から届く受け口の一覧 (移植の単位) / 3.1 HTTP
#pragma once
// HTTP の応答の組み立て (HTTP の経路と、upgrade を断るときに使う)。app/ の外からは使わない。

#include <optional>
#include <string>
#include <string_view>

#include "app/config.hpp"
#include "lapilli/http/server.hpp"
#include "lapilli/json.hpp"

namespace cr::app::front {

using Request = lapilli::http::ServerRequest;
using Response = lapilli::http::ServerResponse;

/** JSON の応答。CORS のヘッダ (frontend_url・資格情報つき) を付ける。 */
Response json_response(const Config& config, int status, const lapilli::json::Json& body);

/** text/plain の応答。送ったら接続を閉じる (keep-alive にしない)。 */
Response text_response(int status, std::string body);

/** 要求のヘッダの値。無ければ空。 */
std::string header_or_empty(const Request& request, std::string_view name);

/** 接続元の IP (信頼するプロキシの後ろなら CF-Connecting-IP)。決められなければ空。 */
std::optional<std::string> client_ip(const Config& config, const Request& request);

} // namespace cr::app::front

#pragma once
// HTTP の応答の組み立て (HTTP の接続と、upgrade を断るときに使う)。app/ の外からは使わない。

#include <string>

#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/string_body.hpp>

#include "app/config.hpp"
#include "lapilli/json.hpp"

namespace cr::app::front {

using Request = boost::beast::http::request<boost::beast::http::string_body>;
using Response = boost::beast::http::response<boost::beast::http::string_body>;

/** JSON の応答。CORS のヘッダ (frontend_url・資格情報つき) を付ける。 */
Response json_response(const Config& config, boost::beast::http::status status, const lapilli::json::Json& body, unsigned version,
                       bool keep_alive);

/** text/plain の応答。送ったら接続を閉じる (keep-alive にしない)。 */
Response text_response(boost::beast::http::status status, std::string body, unsigned version);

/** 接続元のアドレス。取れなければ空。 */
std::string peer_address(const boost::asio::ip::tcp::socket& socket);

} // namespace cr::app::front

// Domain: websocket-transport
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 3. 外から届く受け口の一覧 (移植の単位) / 3.1 HTTP
#include "app/http_reply.hpp"

#include <utility>

#include "core/client_ip.hpp"

namespace cr::app::front {

Response json_response(const Config& config, int status, const lapilli::json::Json& body) {
	Response res;
	res.status = status;
	res.headers.emplace_back("Content-Type", "application/json");
	res.headers.emplace_back("Access-Control-Allow-Origin", config.frontend_url);
	res.headers.emplace_back("Access-Control-Allow-Credentials", "true");
	res.body = lapilli::json::stringify(body);
	return res;
}

Response text_response(int status, std::string body) {
	Response res;
	res.status = status;
	res.headers.emplace_back("Content-Type", "text/plain");
	res.body = std::move(body);
	res.close = true;
	return res;
}

std::string header_or_empty(const Request& request, std::string_view name) {
	return request.header(name).value_or(std::string());
}

std::optional<std::string> client_ip(const Config& config, const Request& request) {
	const std::string cf = header_or_empty(request, "cf-connecting-ip");
	return core::resolve_client_ip(request.remote_address, cf.empty() ? std::nullopt : std::optional<std::string_view>(cf),
	                               config.trusted_proxies);
}

} // namespace cr::app::front

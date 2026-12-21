#include "app/http_reply.hpp"

#include <utility>

#include <boost/beast/http/field.hpp>

namespace cr::app::front {

namespace http = boost::beast::http;

Response json_response(const Config& config, http::status status, const lapilli::json::Json& body, unsigned version,
                       bool keep_alive) {
	Response res{status, version};
	res.set(http::field::content_type, "application/json");
	res.set(http::field::access_control_allow_origin, config.frontend_url);
	res.set(http::field::access_control_allow_credentials, "true");
	res.keep_alive(keep_alive);
	res.body() = lapilli::json::stringify(body);
	res.prepare_payload();
	return res;
}

Response text_response(http::status status, std::string body, unsigned version) {
	Response res{status, version};
	res.set(http::field::content_type, "text/plain");
	res.keep_alive(false);
	res.body() = std::move(body);
	res.prepare_payload();
	return res;
}

std::string peer_address(const boost::asio::ip::tcp::socket& socket) {
	boost::system::error_code ec;
	const auto ep = socket.remote_endpoint(ec);
	return ec ? std::string() : ep.address().to_string();
}

} // namespace cr::app::front

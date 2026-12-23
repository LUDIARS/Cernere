#include "app/outbound.hpp"

#include <stdexcept>

#include "portus/net.hpp"

namespace cr::app {

Outbound make_outbound() {
	return [](const OutboundRequest& request) {
		if (!request.url.starts_with("https://")) throw std::invalid_argument("Outbound requests must use https");
		portus::FetchRequest req;
		req.method = request.method;
		// GitHub と Discord の API は User-Agent の無い要求を断る。
		req.headers.push_back({"User-Agent", "Cernere"});
		for (const auto& [name, value] : request.headers) req.headers.push_back({name, value});
		req.body = request.body;
		req.timeout_ms = request.timeout_ms;
		req.max_response_bytes = request.max_response_bytes;
		auto res = portus::fetch(request.url, req);
		OutboundResponse out;
		out.status = res.status;
		for (const auto& [name, value] : res.headers.all()) out.headers.emplace_back(name, value);
		out.body = std::move(res.body);
		return out;
	};
}

} // namespace cr::app

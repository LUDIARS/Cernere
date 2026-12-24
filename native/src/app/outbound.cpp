// Domain: platform-ops
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 1. 依存の棚卸し (移行前 → 判断) / C++ 化の方針 (2026-12-13 に決定)
#include "app/outbound.hpp"

#include <stdexcept>

#include "lapilli/url.hpp"
#include "portus/net.hpp"

namespace cr::app {

namespace {

OutboundResponse send(const OutboundRequest& request) {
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
}

} // namespace

Outbound make_outbound() {
	return [](const OutboundRequest& request) {
		if (!request.url.starts_with("https://")) throw std::invalid_argument("Outbound requests must use https");
		return send(request);
	};
}

Outbound make_loopback_outbound() {
	return [](const OutboundRequest& request) {
		const auto url = lapilli::url::parse(request.url);
		if (!url || url->protocol != "http:" || (url->hostname != "127.0.0.1" && url->hostname != "localhost" && url->hostname != "[::1]")) {
			throw std::invalid_argument("Only the loopback endpoint is allowed");
		}
		return send(request);
	};
}

} // namespace cr::app

#include "core/client_ip.hpp"

#include <stdexcept>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

#include "lapilli/text.hpp"

namespace cr::core {

namespace {

bool is_ipv4(const std::string& s) {
	unsigned char buf[4];
	return inet_pton(AF_INET, s.c_str(), buf) == 1;
}

bool is_ipv6(const std::string& s) {
	unsigned char buf[16];
	return inet_pton(AF_INET6, s.c_str(), buf) == 1;
}

} // namespace

std::optional<std::string> normalize_ip(std::string_view raw) {
	std::string value = lapilli::text::js_trim(raw);
	if (value.empty()) return std::nullopt;
	const std::string lower = lapilli::text::ascii_lower(value);
	if (lower.rfind("::ffff:", 0) == 0) {
		const std::string v4 = value.substr(7);
		if (is_ipv4(v4)) return v4;
	}
	if (is_ipv4(value) || is_ipv6(value)) return lower;
	return std::nullopt;
}

std::set<std::string> read_trusted_proxies(std::string_view raw) {
	std::set<std::string> out;
	const std::string trimmed = lapilli::text::js_trim(raw);
	if (trimmed.empty()) return out;
	for (const auto& entry : lapilli::text::split(trimmed, ',')) {
		auto ip = normalize_ip(entry);
		if (!ip) {
			const std::string shown = lapilli::text::js_trim(entry);
			throw std::invalid_argument("CERNERE_TRUSTED_PROXIES must list IP addresses: " + (shown.empty() ? std::string("(empty)") : shown));
		}
		out.insert(*ip);
	}
	return out;
}

std::optional<std::string> resolve_client_ip(std::string_view peer, std::optional<std::string_view> cf_connecting_ip,
                                             const std::set<std::string>& trusted, bool require_forwarded) {
	auto peer_ip = normalize_ip(peer);
	if (!peer_ip || trusted.find(*peer_ip) == trusted.end()) return peer_ip;
	if (cf_connecting_ip) {
		if (auto forwarded = normalize_ip(*cf_connecting_ip)) return forwarded;
	}
	if (require_forwarded) return std::nullopt;
	return peer_ip;
}

std::vector<std::string> read_listen_hosts(std::string_view raw) {
	std::vector<std::string> out;
	const std::string trimmed = lapilli::text::js_trim(raw);
	if (trimmed.empty()) return out;
	for (const auto& entry : lapilli::text::split(trimmed, ',')) {
		const std::string host = lapilli::text::js_trim(entry);
		if (host.empty()) throw std::invalid_argument("LISTEN_HOST must not contain empty entries");
		if (host != "localhost" && !is_ipv4(host) && !(host.find(':') != std::string::npos && is_ipv6(host))) {
			throw std::invalid_argument("LISTEN_HOST must be IPv4/IPv6 addresses or localhost, separated by commas");
		}
		bool seen = false;
		for (const auto& h : out) seen = seen || h == host;
		if (!seen) out.push_back(host);
	}
	return out;
}

} // namespace cr::core

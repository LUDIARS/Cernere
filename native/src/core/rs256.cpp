// Domain: authentication
// @implements SPEC-GOOGLE-OIDC-VERIFICATION
#include "core/rs256.hpp"

#include <algorithm>

#include "lapilli/crypto.hpp"

namespace cr::core::rs256 {

namespace {

using jwt::JwtError;
using jwt::JwtErrorKind;

struct Parts {
	std::string_view header, payload, signature, signed_text;
};

Parts split(std::string_view token) {
	const auto first = token.find('.');
	const auto second = first == std::string_view::npos ? first : token.find('.', first + 1);
	if (token.size() > jwt::max_token_bytes || second == std::string_view::npos || token.find('.', second + 1) != std::string_view::npos) {
		throw JwtError(JwtErrorKind::malformed, "jwt malformed");
	}
	return {token.substr(0, first), token.substr(first + 1, second - first - 1), token.substr(second + 1), token.substr(0, second)};
}

Json object(std::string_view segment) {
	lapilli::json::JsonLimits limits;
	limits.max_bytes = jwt::max_token_bytes;
	limits.max_elements = 2048;
	limits.max_depth = 16;
	const auto raw = lapilli::crypto::base64url_decode(segment);
	auto parsed = raw ? lapilli::json::try_parse(*raw, limits) : std::nullopt;
	if (!parsed || !parsed->is_object()) throw JwtError(JwtErrorKind::malformed, "jwt malformed");
	return std::move(*parsed);
}

/** 数でない時刻は断る。無ければ nullopt。 */
std::optional<double> time_claim(const Json& payload, const char* name) {
	const auto it = payload.find(name);
	if (it == payload.end()) return std::nullopt;
	if (!it->is_number()) throw JwtError(JwtErrorKind::claims, std::string("invalid ") + name + " value");
	return lapilli::json::js_number_value(*it);
}

} // namespace

std::optional<std::string> key_id(std::string_view token) {
	try {
		const Json header = object(split(token).header);
		const auto kid = header.find("kid");
		if (header.value("alg", Json()) != "RS256" || kid == header.end() || !kid->is_string()) return std::nullopt;
		return kid->get<std::string>();
	} catch (const JwtError&) {
		return std::nullopt;
	}
}

Json verify(std::string_view token, const rsa::Key& key, std::int64_t now_secs, std::int64_t tolerance_secs) {
	const Parts parts = split(token);
	if (object(parts.header).value("alg", Json()) != "RS256") throw JwtError(JwtErrorKind::algorithm, "invalid algorithm");
	const auto signature = lapilli::crypto::base64url_decode(parts.signature);
	if (!signature || !key.verify_sha256(parts.signed_text, *signature)) throw JwtError(JwtErrorKind::signature, "invalid signature");
	Json payload = object(parts.payload);
	const auto now = static_cast<double>(now_secs), tolerance = static_cast<double>(tolerance_secs);
	if (const auto nbf = time_claim(payload, "nbf"); nbf && *nbf > now + tolerance) {
		throw JwtError(JwtErrorKind::not_before, "jwt not active");
	}
	if (const auto exp = time_claim(payload, "exp"); exp && now >= *exp + tolerance) {
		throw JwtError(JwtErrorKind::expired, "jwt expired");
	}
	return payload;
}

bool has_audience(const Json& payload, std::string_view audience) {
	const auto aud = payload.find("aud");
	if (aud == payload.end()) return false;
	const auto same = [&](const Json& value) { return value.is_string() && value.get_ref<const std::string&>() == audience; };
	return aud->is_array() ? std::any_of(aud->begin(), aud->end(), same) : same(*aud);
}

} // namespace cr::core::rs256

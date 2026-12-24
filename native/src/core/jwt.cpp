// Domain: authentication
// @spec トークン用途・既定値・共通プロフィールの境界 / トークン用途の分離
#include "core/jwt.hpp"

#include <cmath>

#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"

namespace cr::core::jwt {

namespace {

constexpr std::string_view header_hs256 = R"({"alg":"HS256","typ":"JWT"})";

lapilli::json::JsonLimits token_json_limits() {
	lapilli::json::JsonLimits limits;
	limits.max_bytes = max_token_bytes;
	limits.max_elements = 1024;
	limits.max_depth = 8;
	return limits;
}

Json decode_segment(std::string_view segment) {
	const auto raw = lapilli::crypto::base64url_decode(segment);
	if (!raw) throw JwtError(JwtErrorKind::malformed, "jwt malformed");
	auto parsed = lapilli::json::try_parse(*raw, token_json_limits());
	if (!parsed || !parsed->is_object()) throw JwtError(JwtErrorKind::malformed, "jwt malformed");
	return std::move(*parsed);
}

bool non_blank_string(const Json& claims, const char* key) {
	const auto it = claims.find(key);
	if (it == claims.end() || !it->is_string()) return false;
	return !lapilli::text::js_trim(it->get<std::string>()).empty();
}

[[noreturn]] void bad_claims(const char* what) { throw JwtError(JwtErrorKind::claims, what); }

} // namespace

bool is_js_integer(const Json& value) {
	if (value.is_number_integer()) return true;
	if (!value.is_number_float()) return false;
	const double d = value.get<double>();
	return std::isfinite(d) && std::floor(d) == d;
}

bool is_js_safe_integer(const Json& value) {
	if (!is_js_integer(value)) return false;
	constexpr double limit = 9007199254740991.0;
	return std::fabs(lapilli::json::js_number_value(value)) <= limit;
}

std::string sign_hs256(const Json& claims, std::string_view secret, std::int64_t now_secs,
                       std::optional<std::int64_t> expires_in_secs) {
	if (!claims.is_object()) throw JwtError(JwtErrorKind::claims, "claims must be an object");
	Json payload = claims;
	payload["iat"] = now_secs;
	if (expires_in_secs) payload["exp"] = now_secs + *expires_in_secs;
	std::string signing_input = lapilli::crypto::base64url_encode(header_hs256);
	signing_input += '.';
	signing_input += lapilli::crypto::base64url_encode(lapilli::json::stringify(payload));
	const std::string mac = lapilli::crypto::hmac_sha256(secret, signing_input);
	return signing_input + "." + lapilli::crypto::base64url_encode(mac);
}

Json verify_hs256(std::string_view token, std::string_view secret, std::int64_t now_secs) {
	if (token.empty() || token.size() > max_token_bytes) throw JwtError(JwtErrorKind::malformed, "jwt malformed");
	const auto first = token.find('.');
	const auto second = first == std::string_view::npos ? first : token.find('.', first + 1);
	if (second == std::string_view::npos || token.find('.', second + 1) != std::string_view::npos) {
		throw JwtError(JwtErrorKind::malformed, "jwt malformed");
	}
	const Json header = decode_segment(token.substr(0, first));
	const auto alg = header.find("alg");
	if (alg == header.end() || !alg->is_string() || alg->get<std::string>() != "HS256") {
		throw JwtError(JwtErrorKind::algorithm, "invalid algorithm");
	}
	const auto signature = lapilli::crypto::base64url_decode(token.substr(second + 1));
	if (!signature) throw JwtError(JwtErrorKind::signature, "invalid signature");
	const std::string expected = lapilli::crypto::hmac_sha256(secret, token.substr(0, second));
	if (!lapilli::crypto::constant_time_equal(*signature, expected)) {
		throw JwtError(JwtErrorKind::signature, "invalid signature");
	}
	Json payload = decode_segment(token.substr(first + 1, second - first - 1));
	if (const auto nbf = payload.find("nbf"); nbf != payload.end()) {
		if (!nbf->is_number()) throw JwtError(JwtErrorKind::claims, "invalid nbf value");
		if (static_cast<double>(now_secs) < lapilli::json::js_number_value(*nbf)) {
			throw JwtError(JwtErrorKind::not_before, "jwt not active");
		}
	}
	if (const auto exp = payload.find("exp"); exp != payload.end()) {
		if (!exp->is_number()) throw JwtError(JwtErrorKind::claims, "invalid exp value");
		if (static_cast<double>(now_secs) >= lapilli::json::js_number_value(*exp)) {
			throw JwtError(JwtErrorKind::expired, "jwt expired");
		}
	}
	return payload;
}

void check_typed_claims(const Json& claims, std::string_view token_type) {
	const auto type = claims.find("tokenType");
	if (type == claims.end() || !type->is_string() || type->get<std::string>() != token_type) bad_claims("Invalid token purpose or claims");
	if (!non_blank_string(claims, "sub")) bad_claims("Invalid token purpose or claims");
	const auto iat = claims.find("iat");
	const auto exp = claims.find("exp");
	if (iat == claims.end() || exp == claims.end() || !is_js_integer(*iat) || !is_js_integer(*exp) ||
	    lapilli::json::js_number_value(*exp) <= lapilli::json::js_number_value(*iat)) {
		bad_claims("Invalid token purpose or claims");
	}
}

bool is_authentication_evidence(const Json& value) {
	if (!value.is_object() || value.size() != 4) return false;
	for (const char* key : {"authTime", "authTimeMs", "revision"}) {
		const auto it = value.find(key);
		if (it == value.end() || !is_js_integer(*it) || lapilli::json::js_number_value(*it) < 0) return false;
	}
	const auto amr = value.find("amr");
	if (amr == value.end() || !amr->is_array() || amr->empty() || amr->size() > 4) return false;
	for (const auto& entry : *amr) {
		if (!entry.is_string()) return false;
		const auto& s = entry.get_ref<const std::string&>();
		if (s != "pwd" && s != "otp" && s != "mfa" && s != "pop") return false;
	}
	return true;
}

void check_user_access_claims(const Json& claims) {
	check_typed_claims(claims, "user_access");
	if (!non_blank_string(claims, "role") || claims.contains("owner") || claims.contains("scopes") ||
	    claims.contains("projectKey")) {
		bad_claims("Invalid user access token");
	}
	for (const char* key : {"authEpoch", "mfaRevision"}) {
		const auto it = claims.find(key);
		if (it != claims.end() && (!is_js_safe_integer(*it) || lapilli::json::js_number_value(*it) < 0)) {
			bad_claims("Invalid session revision");
		}
	}
	if (const auto device = claims.find("deviceId"); device != claims.end() && !device->is_string()) {
		bad_claims("Invalid device session");
	}
	// readAuthenticationEvidence: null / 無しは「証拠なし」、それ以外は厳格な形。
	if (const auto auth = claims.find("authentication"); auth != claims.end() && !auth->is_null() &&
	                                                     !is_authentication_evidence(*auth)) {
		bad_claims("Invalid authentication evidence");
	}
}

void check_tool_claims(const Json& claims) {
	check_typed_claims(claims, "tool");
	if (!non_blank_string(claims, "owner")) bad_claims("Invalid tool token");
	const auto scopes = claims.find("scopes");
	if (scopes == claims.end() || !scopes->is_array()) bad_claims("Invalid tool token");
	for (const auto& scope : *scopes) {
		if (!scope.is_string()) bad_claims("Invalid tool token");
	}
	if (claims.contains("role") || claims.contains("projectKey")) bad_claims("Invalid tool token");
}

void check_project_claims(const Json& claims) {
	const auto type = claims.find("tokenType");
	if (type == claims.end() || !type->is_string() || type->get<std::string>() != "project") bad_claims("Not a project token");
}

std::optional<std::string> extract_bearer(std::string_view header) {
	constexpr std::string_view prefix = "Bearer ";
	if (header.substr(0, prefix.size()) != prefix) return std::nullopt;
	return std::string(header.substr(prefix.size()));
}

} // namespace cr::core::jwt

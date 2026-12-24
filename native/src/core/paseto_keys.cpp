// Domain: authentication
// @spec PASETO 署名鍵 (project-token) の生成・設定
#include "core/paseto_keys.hpp"

#include "core/time.hpp"
#include "lapilli/crypto.hpp"

#include <stdexcept>

namespace cr::core::paseto {

namespace {

constexpr std::size_t key_bytes = 32;

std::string trim(std::string_view s) {
	const auto first = s.find_first_not_of(" \t\r\n");
	if (first == std::string_view::npos) return {};
	const auto last = s.find_last_not_of(" \t\r\n");
	return std::string(s.substr(first, last - first + 1));
}

std::string decode_base64(const std::string& text, const std::string& what) {
	if (auto raw = lapilli::crypto::base64_decode(text)) return *raw;
	if (auto raw = lapilli::crypto::base64url_decode(text)) return *raw;
	throw std::runtime_error(what + " is not valid base64");
}

VerifyKey parse_previous_key(const std::string& entry) {
	const auto idx = entry.find(':');
	if (idx == std::string::npos || idx == 0) {
		throw std::runtime_error("invalid entry \"" + entry + "\" (expected \"kid:base64\")");
	}
	VerifyKey key;
	key.kid = trim(std::string_view(entry).substr(0, idx));
	if (key.kid.empty()) throw std::runtime_error("invalid entry \"" + entry + "\" (expected \"kid:base64\")");
	key.public_key = decode_base64(trim(std::string_view(entry).substr(idx + 1)), "previous key kid=" + key.kid);
	if (key.public_key.size() != key_bytes) {
		throw std::runtime_error("previous key kid=" + key.kid + " length=" + std::to_string(key.public_key.size()) +
		                         " (expected 32)");
	}
	return key;
}

} // namespace

std::optional<Keyset> load_keys(const EnvSource& env) {
	const auto secret_b64 = env("CERNERE_PASETO_SECRET_KEY");
	const auto public_b64 = env("CERNERE_PASETO_PUBLIC_KEY");
	if (!secret_b64 || secret_b64->empty() || !public_b64 || public_b64->empty()) return std::nullopt;
	try {
		Keyset ks;
		ks.kid = env("CERNERE_PASETO_KID").value_or("v1");
		const std::string secret = decode_base64(*secret_b64, "CERNERE_PASETO_SECRET_KEY");
		ks.public_key = decode_base64(*public_b64, "CERNERE_PASETO_PUBLIC_KEY");
		if (secret.size() == key_bytes) {
			ks.seed = secret;
		} else if (secret.size() == 2 * key_bytes) {
			ks.seed = secret.substr(0, key_bytes); // 末尾 32 バイトは公開鍵の写し
		} else {
			throw std::runtime_error("CERNERE_PASETO_SECRET_KEY length=" + std::to_string(secret.size()) +
			                         " (expected 32 or 64)");
		}
		if (ks.public_key.size() != key_bytes) {
			throw std::runtime_error("CERNERE_PASETO_PUBLIC_KEY length=" + std::to_string(ks.public_key.size()) +
			                         " (expected 32)");
		}
		if (ed25519_public_from_seed(ks.seed) != ks.public_key) {
			throw std::runtime_error("CERNERE_PASETO_PUBLIC_KEY does not match CERNERE_PASETO_SECRET_KEY");
		}
		ks.verify_keys.push_back(VerifyKey{ks.kid, ks.public_key, true});

		if (const auto previous = env("CERNERE_PASETO_PREVIOUS_PUBLIC_KEYS"); previous && !previous->empty()) {
			std::string_view rest = *previous;
			while (true) {
				const auto comma = rest.find(',');
				const std::string entry = trim(rest.substr(0, comma));
				if (!entry.empty()) {
					VerifyKey prev = parse_previous_key(entry);
					for (const auto& k : ks.verify_keys) {
						if (k.kid == prev.kid) {
							throw std::runtime_error("duplicate kid \"" + prev.kid + "\" in CERNERE_PASETO_PREVIOUS_PUBLIC_KEYS");
						}
					}
					ks.verify_keys.push_back(std::move(prev));
				}
				if (comma == std::string_view::npos) break;
				rest.remove_prefix(comma + 1);
			}
		}
		return ks;
	} catch (const std::exception& e) {
		throw std::runtime_error(std::string("PASETO key load failed: ") + e.what());
	}
}

Json public_keys_json(const std::optional<Keyset>& keyset) {
	Json out = Json::array();
	if (!keyset) return out;
	for (const auto& k : keyset->verify_keys) {
		Json entry = Json::object();
		entry["kid"] = k.kid;
		entry["alg"] = "EdDSA";
		entry["public_key"] = lapilli::crypto::base64_encode(k.public_key);
		entry["current"] = k.current;
		out.push_back(std::move(entry));
	}
	return out;
}

std::string sign(const Keyset& keyset, const Json& claims) { return sign_claims(claims, keyset.seed, keyset.kid); }

Json project_claims(const ProjectTokenParams& p, std::int64_t now_ms, const std::string& jti) {
	Json c = Json::object();
	if (p.composite_grant_id) {
		Json grant = Json::object();
		grant["version"] = 1;
		grant["id"] = *p.composite_grant_id;
		c["compositeGrant"] = std::move(grant);
	}
	c["sub"] = p.user_id;
	c["projectKey"] = p.project_key;
	c["role"] = p.role;
	c["displayName"] = p.display_name;
	c["kind"] = "user_for_project";
	c["aud"] = p.audience;
	c["iat"] = to_iso8601(now_ms);
	c["exp"] = to_iso8601(now_ms + p.ttl_sec * 1000);
	c["jti"] = jti;
	return c;
}

Json verify(const Keyset& keyset, std::string_view token, const std::string& expected_audience, std::int64_t now_ms) {
	if (expected_audience.empty()) {
		throw PasetoError(PasetoErrorKind::claim_invalid, "expectedAudience is required for project-token verification");
	}
	ConsumeOptions options;
	options.now_ms = now_ms;
	options.audience = expected_audience;
	std::optional<PasetoError> last;
	for (const auto& key : keyset.verify_keys) {
		try {
			return verify_claims(token, key.public_key, options);
		} catch (const PasetoError& e) {
			last = e;
		}
	}
	throw PasetoError(last ? last->kind() : PasetoErrorKind::verification_failed,
	                  std::string("PASETO verification failed: ") + (last ? last->what() : "no key"));
}

Json verify_project_token(const Keyset& keyset, std::string_view token, const std::string& expected_audience,
                          std::int64_t now_ms) {
	Json payload = verify(keyset, token, expected_audience, now_ms);
	const auto kind = payload.find("kind");
	if (kind == payload.end() || !kind->is_string() || kind->get<std::string>() != "user_for_project") {
		throw PasetoError(PasetoErrorKind::claim_invalid,
		                  "PASETO verification failed: invalid token kind: " +
		                      (kind != payload.end() && kind->is_string() ? kind->get<std::string>() : std::string("undefined")));
	}
	return payload;
}

} // namespace cr::core::paseto

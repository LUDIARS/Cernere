// Domain: authentication
#include "core/paseto.hpp"

#include <memory>

#include <openssl/evp.h>

#include "core/time.hpp"
#include "lapilli/crypto.hpp"

namespace cr::core::paseto {

namespace {

constexpr std::size_t ed25519_key_bytes = 32;
constexpr std::size_t ed25519_sig_bytes = 64;

struct PkeyFree {
	void operator()(EVP_PKEY* p) const noexcept { EVP_PKEY_free(p); }
};
struct MdCtxFree {
	void operator()(EVP_MD_CTX* p) const noexcept { EVP_MD_CTX_free(p); }
};
using Pkey = std::unique_ptr<EVP_PKEY, PkeyFree>;
using MdCtx = std::unique_ptr<EVP_MD_CTX, MdCtxFree>;

const unsigned char* bytes(std::string_view s) { return reinterpret_cast<const unsigned char*>(s.data()); }

Pkey private_key(std::string_view seed) {
	if (seed.size() != ed25519_key_bytes) throw PasetoError(PasetoErrorKind::key, "Ed25519 seed must be 32 bytes");
	Pkey key(EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, bytes(seed), seed.size()));
	if (!key) throw PasetoError(PasetoErrorKind::key, "invalid Ed25519 seed");
	return key;
}

Pkey public_key_of(std::string_view pub) {
	if (pub.size() != ed25519_key_bytes) throw PasetoError(PasetoErrorKind::key, "Ed25519 public key must be 32 bytes");
	Pkey key(EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, bytes(pub), pub.size()));
	if (!key) throw PasetoError(PasetoErrorKind::key, "invalid Ed25519 public key");
	return key;
}

std::string le64(std::uint64_t n) {
	std::string out(8, '\0');
	for (int i = 0; i < 8; ++i) {
		// PASETO の仕様どおり最上位ビットは 0 にする (le64.js と同じ)。
		if (i == 7) n &= 0x7f;
		out[static_cast<std::size_t>(i)] = static_cast<char>(n & 0xff);
		n >>= 8;
	}
	return out;
}

/** 正準形の base64url だけを受ける (詰め物なし、再エンコードで同じ文字列になる)。 */
std::optional<std::string> strict_b64url(std::string_view text) {
	auto raw = lapilli::crypto::base64url_decode(text);
	if (!raw || lapilli::crypto::base64url_encode(*raw) != text) return std::nullopt;
	return raw;
}

std::int64_t claim_time(const Json& payload, const char* name) {
	const auto& value = payload[name];
	if (!value.is_string()) throw PasetoError(PasetoErrorKind::claim_invalid, std::string("payload.") + name + " must be a string");
	const auto ms = core::parse_iso8601(value.get<std::string>());
	// new Date(x).getTime() が 0 / NaN のときも Node は「不正」と扱う。
	if (!ms || *ms == 0) {
		throw PasetoError(PasetoErrorKind::claim_invalid, std::string("payload.") + name + " must be a valid ISO8601 string");
	}
	return *ms;
}

void string_claim(const Json& payload, const char* name, const std::optional<std::string>& expected, const char* mismatch) {
	if (payload.contains(name) && !payload[name].is_string()) {
		throw PasetoError(PasetoErrorKind::claim_invalid, std::string("payload.") + name + " must be a string");
	}
	if (expected && (!payload.contains(name) || payload[name].get<std::string>() != *expected)) {
		throw PasetoError(PasetoErrorKind::claim_invalid, mismatch);
	}
}

} // namespace

std::string pae(const std::vector<std::string_view>& pieces) {
	std::string out = le64(pieces.size());
	for (const auto piece : pieces) {
		out += le64(piece.size());
		out.append(piece);
	}
	return out;
}

std::string ed25519_public_from_seed(std::string_view seed) {
	const auto key = private_key(seed);
	std::string pub(ed25519_key_bytes, '\0');
	std::size_t len = pub.size();
	if (EVP_PKEY_get_raw_public_key(key.get(), reinterpret_cast<unsigned char*>(pub.data()), &len) != 1 || len != ed25519_key_bytes) {
		throw PasetoError(PasetoErrorKind::key, "cannot derive Ed25519 public key");
	}
	return pub;
}

std::string sign_v4_public(std::string_view message, std::string_view seed, std::string_view footer,
                           std::string_view implicit_assertion) {
	const auto key = private_key(seed);
	const std::string m2 = pae({v4_public_header, message, footer, implicit_assertion});
	MdCtx ctx(EVP_MD_CTX_new());
	std::string sig(ed25519_sig_bytes, '\0');
	std::size_t sig_len = sig.size();
	if (!ctx || EVP_DigestSignInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) != 1 ||
	    EVP_DigestSign(ctx.get(), reinterpret_cast<unsigned char*>(sig.data()), &sig_len, bytes(m2), m2.size()) != 1 ||
	    sig_len != ed25519_sig_bytes) {
		throw PasetoError(PasetoErrorKind::key, "Ed25519 signing failed");
	}
	std::string token(v4_public_header);
	token += lapilli::crypto::base64url_encode(std::string(message) + sig);
	if (!footer.empty()) token += "." + lapilli::crypto::base64url_encode(footer);
	return token;
}

Verified verify_v4_public(std::string_view token, std::string_view public_key, std::string_view implicit_assertion) {
	const auto key = public_key_of(public_key);
	if (token.size() > max_token_bytes) throw PasetoError(PasetoErrorKind::invalid, "token is too large");
	if (token.substr(0, v4_public_header.size()) != v4_public_header) {
		throw PasetoError(PasetoErrorKind::invalid, "token is not a v4.public PASETO");
	}
	const auto rest = token.substr(v4_public_header.size());
	const auto dot = rest.find('.');
	const auto body_text = rest.substr(0, dot);
	const auto footer_text = dot == std::string_view::npos ? std::string_view() : rest.substr(dot + 1);
	if (footer_text.find('.') != std::string_view::npos) throw PasetoError(PasetoErrorKind::invalid, "token is not a PASETO formatted value");
	const auto raw = strict_b64url(body_text);
	const auto footer = strict_b64url(footer_text);
	if (!raw || !footer || raw->size() < ed25519_sig_bytes) {
		throw PasetoError(PasetoErrorKind::invalid, "token is not a PASETO formatted value");
	}
	Verified out{raw->substr(0, raw->size() - ed25519_sig_bytes), *footer};
	const std::string sig = raw->substr(raw->size() - ed25519_sig_bytes);
	const std::string m2 = pae({v4_public_header, out.message, out.footer, implicit_assertion});
	MdCtx ctx(EVP_MD_CTX_new());
	if (!ctx || EVP_DigestVerifyInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) != 1 ||
	    EVP_DigestVerify(ctx.get(), bytes(sig), sig.size(), bytes(m2), m2.size()) != 1) {
		throw PasetoError(PasetoErrorKind::verification_failed, "invalid signature");
	}
	return out;
}

std::string sign_claims(const Json& claims, std::string_view seed, const std::optional<std::string>& kid) {
	if (!claims.is_object()) throw PasetoError(PasetoErrorKind::invalid, "payload must be a plain object");
	Json payload = claims;
	if (kid) {
		payload.erase("kid");
		payload["kid"] = *kid;
	}
	return sign_v4_public(lapilli::json::stringify(payload), seed);
}

void assert_claims(const Json& payload, const ConsumeOptions& o) {
	string_claim(payload, "iss", o.issuer, "issuer mismatch");
	string_claim(payload, "sub", o.subject, "subject mismatch");
	string_claim(payload, "aud", o.audience, "audience mismatch");
	const std::int64_t tol = o.clock_tolerance_ms;
	std::optional<std::int64_t> iat;
	if (payload.contains("iat")) {
		iat = claim_time(payload, "iat");
		if (!o.ignore_iat && *iat > o.now_ms + tol) throw PasetoError(PasetoErrorKind::claim_invalid, "token issued in the future");
	}
	if (payload.contains("nbf")) {
		const auto nbf = claim_time(payload, "nbf");
		if (!o.ignore_nbf && nbf > o.now_ms + tol) throw PasetoError(PasetoErrorKind::claim_invalid, "token is not active yet");
	}
	if (payload.contains("exp")) {
		const auto exp = claim_time(payload, "exp");
		if (!o.ignore_exp && exp <= o.now_ms - tol) throw PasetoError(PasetoErrorKind::claim_invalid, "token is expired");
	}
	if (o.max_token_age_ms) {
		if (!iat) throw PasetoError(PasetoErrorKind::claim_invalid, "missing iat claim");
		if (*iat + *o.max_token_age_ms < o.now_ms + tol) throw PasetoError(PasetoErrorKind::claim_invalid, "maxTokenAge exceeded");
	}
}

Json verify_claims(std::string_view token, std::string_view public_key, const ConsumeOptions& options) {
	const auto verified = verify_v4_public(token, public_key);
	std::string why;
	auto payload = lapilli::json::try_parse(verified.message, {}, &why);
	if (!payload || !payload->is_object()) throw PasetoError(PasetoErrorKind::invalid, "All PASETO payloads MUST be a JSON object");
	assert_claims(*payload, options);
	return *payload;
}

} // namespace cr::core::paseto

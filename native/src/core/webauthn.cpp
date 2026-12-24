// Domain: authentication
#include "core/webauthn.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/url.hpp"
#include <algorithm>
#include <map>
#include <memory>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>

namespace cr::core::webauthn {
namespace {
using namespace lapilli::crypto;
using View = std::string_view;
void require(bool ok, const char *message = "Invalid WebAuthn response") {
	if (!ok)
		throw Invalid(message);
}

// Definite-length CTAP CBOR. Keep slices into the signed bytes, never re-encode a key.
struct Reader {
	View rest;
	View take(std::uint64_t n) {
		require(n <= rest.size());
		auto v = rest.substr(0, n);
		rest.remove_prefix(n);
		return v;
	}
	std::uint64_t number(unsigned n) {
		std::uint64_t value = 0;
		for (unsigned char c : take(n))
			value = (value << 8) | c;
		return value;
	}
	unsigned type() const {
		require(!rest.empty());
		return static_cast<unsigned char>(rest.front()) >> 5;
	}
	std::uint64_t head(unsigned expected) {
		require(type() == expected);
		unsigned v = number(1) & 31;
		require(v <= 27);
		return v < 24 ? v : number(1u << (v - 24));
	}
	std::int64_t integer() {
		auto t = type();
		require(t < 2);
		auto n = head(t);
		require(n <= INT64_MAX);
		return t ? -1 - static_cast<std::int64_t>(n) : static_cast<std::int64_t>(n);
	}
	View bytes(unsigned t = 2) { return take(head(t)); }
	View item(unsigned depth = 0) {
		require(depth < 12);
		auto start = rest;
		auto t = type();
		auto n = head(t);
		if (t == 2 || t == 3)
			take(n);
		else if (t == 4 || t == 5) {
			require(n <= 256);
			for (unsigned i = 0; i < n; ++i) {
				if (t == 5)
					item(depth + 1);
				item(depth + 1);
			}
		} else
			require(t != 6);
		return start.substr(0, start.size() - rest.size());
	}
	template <class Key> auto fields() {
		std::map<Key, View> out;
		auto n = head(5);
		require(n <= 32);
		for (unsigned i = 0; i < n; ++i) {
			Key key;
			if constexpr (std::is_same_v<Key, View>)
				key = bytes(3);
			else
				key = integer();
			require(out.emplace(key, item()).second);
		}
		require(rest.empty());
		return out;
	}
};

using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
struct PublicKey {
	Key key{nullptr, EVP_PKEY_free};
	std::int64_t alg;
	explicit PublicKey(View cose) {
		auto m = Reader{cose}.fields<std::int64_t>();
		auto kty = Reader{m[1]}.integer();
		alg = Reader{m[3]}.integer();
		auto x = Reader{m[-2]}.bytes();
		if (alg == -8) {
			require(kty == 1 && Reader{m[-1]}.integer() == 6 && x.size() == 32);
			key.reset(EVP_PKEY_new_raw_public_key_ex(nullptr, "ED25519", nullptr,
			                                         reinterpret_cast<const unsigned char *>(x.data()), x.size()));
			require(bool(key));
			return;
		}
		std::unique_ptr<OSSL_PARAM_BLD, decltype(&OSSL_PARAM_BLD_free)> b(OSSL_PARAM_BLD_new(), OSSL_PARAM_BLD_free);
		require(bool(b));
		std::string point;
		using BN = std::unique_ptr<BIGNUM, decltype(&BN_free)>;
		BN n(nullptr, BN_free), e(nullptr, BN_free);
		if (alg == -7) {
			auto y = Reader{m[-3]}.bytes();
			require(kty == 2 && Reader{m[-1]}.integer() == 1 && x.size() == 32 && y.size() == 32);
			point = "\x04";
			point += x;
			point += y;
			require(OSSL_PARAM_BLD_push_utf8_string(b.get(), OSSL_PKEY_PARAM_GROUP_NAME, "prime256v1", 0) == 1 &&
			        OSSL_PARAM_BLD_push_octet_string(b.get(), OSSL_PKEY_PARAM_PUB_KEY, point.data(), point.size()) ==
			            1);
		} else {
			require(alg == -257 && kty == 3);
			auto modulus = Reader{m[-1]}.bytes();
			require(modulus.size() >= 256 && modulus.size() <= 1024 && !x.empty() && x.size() <= 8);
			n.reset(BN_bin2bn(reinterpret_cast<const unsigned char *>(modulus.data()), modulus.size(), nullptr));
			e.reset(BN_bin2bn(reinterpret_cast<const unsigned char *>(x.data()), x.size(), nullptr));
			require(n && e && BN_num_bits(n.get()) >= 2048 &&
			        OSSL_PARAM_BLD_push_BN(b.get(), OSSL_PKEY_PARAM_RSA_N, n.get()) == 1 &&
			        OSSL_PARAM_BLD_push_BN(b.get(), OSSL_PKEY_PARAM_RSA_E, e.get()) == 1);
		}
		std::unique_ptr<OSSL_PARAM, decltype(&OSSL_PARAM_free)> params(OSSL_PARAM_BLD_to_param(b.get()),
		                                                               OSSL_PARAM_free);
		using Ctx = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;
		Ctx ctx(EVP_PKEY_CTX_new_from_name(nullptr, alg == -7 ? "EC" : "RSA", nullptr), EVP_PKEY_CTX_free);
		EVP_PKEY *raw = nullptr;
		require(ctx && params && EVP_PKEY_fromdata_init(ctx.get()) == 1 &&
		        EVP_PKEY_fromdata(ctx.get(), &raw, EVP_PKEY_PUBLIC_KEY, params.get()) == 1);
		key.reset(raw);
		ctx.reset(EVP_PKEY_CTX_new(key.get(), nullptr));
		require(ctx && EVP_PKEY_public_check(ctx.get()) == 1);
	}
	void verify(View sig, View data) const {
		std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
		require(ctx &&
		            EVP_DigestVerifyInit(ctx.get(), nullptr, alg == -8 ? nullptr : EVP_sha256(), nullptr, key.get()) ==
		                1 &&
		            EVP_DigestVerify(ctx.get(), reinterpret_cast<const unsigned char *>(sig.data()), sig.size(),
		                             reinterpret_cast<const unsigned char *>(data.data()), data.size()) == 1,
		        "Unauthorized: passkey signature failed");
	}
};

std::string field(const Json &j, const char *k) {
	auto it = j.find(k);
	require(it != j.end() && it->is_string());
	return it->get<std::string>();
}
std::string decode(const Json &j, const char *k) {
	auto data = base64url_decode(field(j, k));
	require(data && !data->empty());
	return *data;
}
std::string client(const Json &r, const Context &c, const char *type) {
	require(field(r, "type") == "public-key" && field(r, "id") == field(r, "rawId") && r.contains("response"));
	auto raw = decode(r.at("response"), "clientDataJSON");
	auto j = lapilli::json::try_parse(raw);
	require(j && j->is_object(), "Invalid WebAuthn client data");
	if (j->contains("crossOrigin")) {
		require(j->at("crossOrigin").is_boolean(), "Invalid WebAuthn cross origin flag");
		if (j->at("crossOrigin") == true) {
			require(!c.frames.empty(), "Missing WebAuthn embedding allowlist");
			if (!c.legacy || j->contains("topOrigin")) {
				require(j->contains("topOrigin") && j->at("topOrigin").is_string(), "Invalid WebAuthn top origin");
				auto top = field(*j, "topOrigin");
				auto url = lapilli::url::parse(top);
				require(url && url->origin() == top && std::ranges::find(c.frames, top) != c.frames.end(),
				        "Untrusted WebAuthn embedding origin");
			}
		}
	}
	require(field(*j, "type") == type && !c.challenge.empty() && field(*j, "challenge") == c.challenge &&
	        std::ranges::find(c.origins, field(*j, "origin")) != c.origins.end());
	if (j->contains("tokenBinding")) {
		auto status = field(j->at("tokenBinding"), "status");
		require(status == "present" || status == "supported" || status == (View(type) == "webauthn.create" ? "not-supported" : "notSupported"));
	}
	return sha256_raw(raw);
}
Credential auth_data(View data, const Context &c, bool create) {
	Reader in{data};
	require(in.take(32) == sha256_raw(c.rp));
	auto flags = in.number(1);
	require((flags & 5) == 5 && bool(flags & 64) == create && (!(flags & 16) || (flags & 8)));
	Credential out{"", "", "", static_cast<std::uint32_t>(in.number(4)), bool(flags & 8), bool(flags & 16)};
	if (create) {
		auto hex = to_hex(in.take(16));
		for (auto pos : {20, 16, 12, 8})
			hex.insert(pos, "-");
		out.aaguid = hex;
		auto size = in.number(2);
		require(size > 0 && size <= 1023);
		out.id = base64url_encode(in.take(size));
		out.cose = in.item();
	}
	if (flags & 128) {
		require(in.type() == 5);
		in.item();
	}
	require(in.rest.empty());
	return out;
}
} // namespace
Credential registration(const Json &r, const Context &c) {
	auto hash = client(r, c, "webauthn.create");
	auto blob = decode(r.at("response"), "attestationObject");
	auto m = Reader{blob}.fields<View>();
	auto fmt = Reader{m["fmt"]}.bytes(3);
	auto data = Reader{m["authData"]}.bytes();
	auto stmt = Reader{m["attStmt"]}.fields<View>();
	auto out = auth_data(data, c, true);
	require(out.id == field(r, "id"));
	PublicKey key(out.cose);
	require(c.allow_ed25519 || key.alg != -8);
	if (fmt == "none")
		require(stmt.empty());
	else {
		require(fmt == "packed" && stmt.size() == 2 && Reader{stmt["alg"]}.integer() == key.alg);
		key.verify(Reader{stmt["sig"]}.bytes(), std::string(data) + hash);
	}
	return out;
}
std::uint32_t assertion(const Json &r, const Context &c, View cose, std::int64_t counter) {
	auto hash = client(r, c, "webauthn.get");
	const auto &response = r.at("response");
	require(!response.contains("userHandle") || response.at("userHandle").is_null() ||
	        response.at("userHandle").is_string());
	auto data = decode(response, "authenticatorData");
	auto out = auth_data(data, c, false);
	require((!counter && !out.counter) || out.counter > counter);
	PublicKey(cose).verify(decode(response, "signature"), data + hash);
	return out.counter;
}
} // namespace cr::core::webauthn

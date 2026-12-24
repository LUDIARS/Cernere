// Domain: oidc-provider
#include "core/rsa.hpp"

#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/decoder.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>

#include "lapilli/crypto.hpp"

namespace cr::core::rsa {

namespace {

template <auto Free>
struct Deleter {
	template <class T>
	void operator()(T* p) const noexcept {
		Free(p);
	}
};
using Bio = std::unique_ptr<BIO, Deleter<BIO_free_all>>;
using Pkey = std::unique_ptr<EVP_PKEY, Deleter<EVP_PKEY_free>>;
using PkeyCtx = std::unique_ptr<EVP_PKEY_CTX, Deleter<EVP_PKEY_CTX_free>>;
using MdCtx = std::unique_ptr<EVP_MD_CTX, Deleter<EVP_MD_CTX_free>>;
using Bignum = std::unique_ptr<BIGNUM, Deleter<BN_free>>;

const unsigned char* bytes(std::string_view s) { return reinterpret_cast<const unsigned char*>(s.data()); }

Bio input(std::string_view pem) {
	if (pem.empty() || pem.size() > 64 * 1024) throw RsaError("Invalid RSA key");
	Bio bio(BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())));
	if (!bio) throw RsaError("Invalid RSA key");
	return bio;
}

// 暗号化された PEM で端末に入力を求めさせない (常駐サーバの起動が止まる)。
int no_passphrase(char*, int, int, void*) { return -1; }

std::shared_ptr<EVP_PKEY> checked(Pkey key) {
	if (!key || EVP_PKEY_is_a(key.get(), "RSA") != 1) throw RsaError("The key must be an RSA key");
	if (EVP_PKEY_get_bits(key.get()) < minimum_bits) throw RsaError("The RSA key must have at least 2048 bits");
	return std::shared_ptr<EVP_PKEY>(key.release(), EVP_PKEY_free);
}

std::string drain(BIO* bio) {
	char* data = nullptr;
	const long size = BIO_get_mem_data(bio, &data);
	if (size <= 0 || data == nullptr) throw RsaError("Could not write the RSA key");
	return std::string(data, static_cast<std::size_t>(size));
}

Bignum number(EVP_PKEY* key, const char* name) {
	BIGNUM* raw = nullptr;
	if (EVP_PKEY_get_bn_param(key, name, &raw) != 1) throw RsaError("Could not read the RSA key");
	return Bignum(raw);
}

std::string base64url(const BIGNUM* n) {
	std::string raw(static_cast<std::size_t>(BN_num_bytes(n)), '\0');
	BN_bn2bin(n, reinterpret_cast<unsigned char*>(raw.data()));
	return lapilli::crypto::base64url_encode(raw);
}

std::string jwk_part(const Json& jwk, const char* name) {
	const auto it = jwk.find(name);
	if (it == jwk.end() || !it->is_string()) throw RsaError("Invalid RSA JWK");
	auto raw = lapilli::crypto::base64url_decode(it->get_ref<const std::string&>());
	if (!raw || raw->empty() || raw->size() > 1024) throw RsaError("Invalid RSA JWK");
	return std::move(*raw);
}

} // namespace

Key Key::private_from_pem(std::string_view pem) {
	const auto bio = input(pem);
	Pkey key(PEM_read_bio_PrivateKey(bio.get(), nullptr, no_passphrase, nullptr));
	if (!key) throw RsaError("Invalid RSA private key");
	return Key(checked(std::move(key)), true);
}

Key Key::public_from_pem(std::string_view pem) {
	if (pem.find("PRIVATE KEY-----") != std::string_view::npos) {
		// 公開部分だけを持つ鍵に作り直す (秘密鍵を検証側の状態に残さない)。
		return public_from_pem(private_from_pem(pem).public_pem());
	}
	const auto bio = input(pem);
	EVP_PKEY* raw = nullptr;
	std::unique_ptr<OSSL_DECODER_CTX, Deleter<OSSL_DECODER_CTX_free>> decoder(
	    OSSL_DECODER_CTX_new_for_pkey(&raw, "PEM", nullptr, "RSA", EVP_PKEY_PUBLIC_KEY, nullptr, nullptr));
	const bool ok = decoder && OSSL_DECODER_from_bio(decoder.get(), bio.get()) == 1;
	Pkey key(raw);
	if (!ok || !key) throw RsaError("The key must be an RSA public key");
	return Key(checked(std::move(key)), false);
}

Key Key::public_from_jwk(const Json& jwk) {
	if (!jwk.is_object() || jwk.value("kty", Json()) != "RSA") throw RsaError("Invalid RSA JWK");
	const auto n_raw = jwk_part(jwk, "n");
	const auto e_raw = jwk_part(jwk, "e");
	const Bignum n(BN_bin2bn(bytes(n_raw), static_cast<int>(n_raw.size()), nullptr));
	const Bignum e(BN_bin2bn(bytes(e_raw), static_cast<int>(e_raw.size()), nullptr));
	std::unique_ptr<OSSL_PARAM_BLD, Deleter<OSSL_PARAM_BLD_free>> builder(OSSL_PARAM_BLD_new());
	if (!n || !e || !builder || OSSL_PARAM_BLD_push_BN(builder.get(), OSSL_PKEY_PARAM_RSA_N, n.get()) != 1 ||
	    OSSL_PARAM_BLD_push_BN(builder.get(), OSSL_PKEY_PARAM_RSA_E, e.get()) != 1) {
		throw RsaError("Invalid RSA JWK");
	}
	const std::unique_ptr<OSSL_PARAM, Deleter<OSSL_PARAM_free>> params(OSSL_PARAM_BLD_to_param(builder.get()));
	const PkeyCtx ctx(EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr));
	EVP_PKEY* raw = nullptr;
	const bool ok = params && ctx && EVP_PKEY_fromdata_init(ctx.get()) == 1 &&
	                EVP_PKEY_fromdata(ctx.get(), &raw, EVP_PKEY_PUBLIC_KEY, params.get()) == 1;
	Pkey key(raw);
	if (!ok) throw RsaError("Invalid RSA JWK");
	return Key(checked(std::move(key)), false);
}

Key Key::generate() {
	Pkey key(EVP_RSA_gen(static_cast<unsigned int>(minimum_bits)));
	if (!key) throw RsaError("Could not generate an RSA key");
	return Key(checked(std::move(key)), true);
}

std::string Key::private_pem() const {
	const Bio bio(BIO_new(BIO_s_mem()));
	if (!private_ || !bio || PEM_write_bio_PKCS8PrivateKey(bio.get(), key_.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1) {
		throw RsaError("Could not write the RSA private key");
	}
	return drain(bio.get());
}

std::string Key::public_pem() const {
	const Bio bio(BIO_new(BIO_s_mem()));
	if (!bio || PEM_write_bio_PUBKEY(bio.get(), key_.get()) != 1) throw RsaError("Could not write the RSA public key");
	return drain(bio.get());
}

Json Key::public_jwk() const {
	Json out = Json::object();
	out["kty"] = "RSA";
	out["n"] = base64url(number(key_.get(), OSSL_PKEY_PARAM_RSA_N).get());
	out["e"] = base64url(number(key_.get(), OSSL_PKEY_PARAM_RSA_E).get());
	return out;
}

std::string Key::sign_sha256(std::string_view data) const {
	const MdCtx ctx(EVP_MD_CTX_new());
	std::size_t size = 0;
	if (!private_ || !ctx || EVP_DigestSignInit(ctx.get(), nullptr, EVP_sha256(), nullptr, key_.get()) != 1 ||
	    EVP_DigestSign(ctx.get(), nullptr, &size, bytes(data), data.size()) != 1) {
		throw RsaError("RS256 signing failed");
	}
	std::string signature(size, '\0');
	if (EVP_DigestSign(ctx.get(), reinterpret_cast<unsigned char*>(signature.data()), &size, bytes(data), data.size()) != 1) {
		throw RsaError("RS256 signing failed");
	}
	signature.resize(size);
	return signature;
}

bool Key::verify_sha256(std::string_view data, std::string_view signature) const {
	const MdCtx ctx(EVP_MD_CTX_new());
	if (!ctx || EVP_DigestVerifyInit(ctx.get(), nullptr, EVP_sha256(), nullptr, key_.get()) != 1) {
		throw RsaError("RS256 verification failed");
	}
	return EVP_DigestVerify(ctx.get(), bytes(signature), signature.size(), bytes(data), data.size()) == 1;
}

std::string sign_jwt(const Json& claims, const Key& key, const std::string& kid, std::int64_t now_secs, std::int64_t expires_in_secs) {
	Json header = Json::object();
	header["alg"] = "RS256";
	header["typ"] = "JWT";
	header["kid"] = kid;
	Json payload = claims;
	payload["iat"] = now_secs;
	payload["exp"] = now_secs + expires_in_secs;
	using lapilli::crypto::base64url_encode;
	const std::string signing_input =
	    base64url_encode(lapilli::json::stringify(header)) + "." + base64url_encode(lapilli::json::stringify(payload));
	return signing_input + "." + base64url_encode(key.sign_sha256(signing_input));
}

} // namespace cr::core::rsa

// Domain: authentication
// @spec 認証フロー一覧 / 7. Discord account link / unlink / 登録したブラウザーからの Composite ログイン
// auth/composite-device-proof.ts. Device proof never produces a user JWT or device cookie.
#include "app/device_proof.hpp"
#include "app/input_uuid.hpp"
#include "app/user_session.hpp"
#include "core/integer.hpp"
#include "core/jwt.hpp"
#include "core/openssl_bytes.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include <algorithm>
#include <memory>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/x509.h>

namespace cr::app::device_proof {
namespace {
using namespace lapilli::crypto;
using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
[[noreturn]] void invalid() { throw AppError(401, "Device verification failed"); }
std::string text(const Json &p, const char *key) {
	auto v = p.find(key);
	return v != p.end() && v->is_string() ? v->get<std::string>() : "";
}
Key public_key(const std::string &encoded) {
	auto bad = AppError(400, "Invalid device public key");
	if (encoded.size() != 122)
		throw bad;
	auto bytes = base64url_decode(encoded);
	// Canonical P-256 SPKI with uncompressed point, named curve parameters only.
	if (!bytes || base64url_encode(*bytes) != encoded || bytes->size() != 91 ||
	    !to_hex(*bytes).starts_with("3059301306072a8648ce3d020106082a8648ce3d03010703420004"))
		throw bad;
	const auto* raw = core::openssl_bytes(std::string_view(*bytes));
	const auto* end = raw + bytes->size();
	Key key(d2i_PUBKEY(nullptr, &raw, static_cast<long>(bytes->size())), EVP_PKEY_free);
	if (!key || raw != end || EVP_PKEY_is_a(key.get(), "EC") != 1)
		throw bad;
	std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> ctx(EVP_PKEY_CTX_new(key.get(), nullptr),
	                                                                EVP_PKEY_CTX_free);
	if (!ctx || EVP_PKEY_public_check(ctx.get()) != 1)
		throw bad;
	return key;
}
void verify_signature(const std::string &encoded, const std::string &challenge, const std::string &sig) {
	auto key = public_key(encoded);
	auto raw = base64url_decode(sig);
	if (!raw || raw->size() != 64 || base64url_encode(*raw) != sig)
		invalid();
	const auto* data = core::openssl_bytes(std::string_view(*raw));
	std::unique_ptr<ECDSA_SIG, decltype(&ECDSA_SIG_free)> pair(ECDSA_SIG_new(), ECDSA_SIG_free);
	std::unique_ptr<BIGNUM, decltype(&BN_free)> r(BN_bin2bn(data, 32, nullptr), BN_free),
	    s(BN_bin2bn(data + 32, 32, nullptr), BN_free);
	if (!pair || !r || !s || ECDSA_SIG_set0(pair.get(), r.get(), s.get()) != 1)
		invalid();
	r.release();
	s.release();
	unsigned char der[80];
	auto dst = der;
	auto size = i2d_ECDSA_SIG(pair.get(), &dst);
	std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
	if (size <= 0 || !ctx || EVP_DigestVerifyInit(ctx.get(), nullptr, EVP_sha256(), nullptr, key.get()) != 1 ||
	    EVP_DigestVerify(ctx.get(), der, static_cast<std::size_t>(size),
	                     core::openssl_bytes(challenge), challenge.size()) != 1)
		invalid();
}
} // namespace
void validate_key(const std::string &key) { public_key(key); }
std::string tag(const Config &c, const AuthRequestCtx &ctx) {
	if (ctx.origin.empty())
		throw AppError(403, "Origin header is required");
	if (std::find(c.webauthn_origins.begin(), c.webauthn_origins.end(), ctx.origin) == c.webauthn_origins.end())
		throw AppError(403, "Origin is not allowed");
	if (!c.device_sessions_enabled || !c.device_keys || c.device_keys->master.size() != 32 || !ctx.device_ip)
		throw AppError(403, "Registered device access is unavailable");
	if (ctx.device_ip->starts_with("127.") || *ctx.device_ip == "::1")
		throw AppError(403, "Client IP is unavailable");
	return base64url_encode(
	    hmac_sha256(c.device_keys->master, std::string("composite-device-ip") + '\0' + *ctx.device_ip));
}
std::string enroll(AuthDeps &d, const Json &intent, const Json &actor, const std::string &ip) {
	auto id = random_uuid(), user = text(actor, "userId"), key = text(intent, "devicePublicKey");
	const auto &keys = *d.config.device_keys;
	auto hash = hmac_sha256_hex(keys.verify, "cdt1" + id + base64url_encode(random_bytes(32)));
	auto rows =
	    d.db.query("INSERT INTO device_credentials(id,user_id,root_passkey_id,client_kind,token_key_id,authentication,"
	               "auth_epoch,generation,current_secret_hash,expires_at,proof_public_key,proof_project,proof_ip_tag) "
	               "SELECT $1,u.id,p.id,'browser',$4,$5::jsonb,u.auth_epoch,0,$6,now()+interval '30 days',$7,$8,$9 "
	               "FROM users u JOIN passkeys p ON p.user_id=u.id WHERE u.id=$2 AND p.id=$3 AND p.revoked_at IS NULL "
	               "AND u.auth_epoch=$10 AND u.mfa_revision=$11 RETURNING id",
	               {id, user, text(actor, "rootPasskeyId"), keys.id, actor.at("authentication").dump(), hash, key,
	                text(intent.at("binding"), "projectKey"), ip, actor.at("authEpoch").dump(),
	                actor.at("authentication").at("revision").dump()});
	if (rows.empty())
		invalid();
	return id;
}
Json verify(AuthDeps &d, const Json &p, const Json &binding, const std::string &ip, bool begin) {
	d.sessions.check_rate_limit("device-proof:" + ip, 120, 60);
	auto id = text(p, "deviceId"), mode = text(p, "targetMode"), state = text(p, "state"),
	     project = text(binding, "projectKey");
	if (!is_input_uuid(id) || (mode != "redirect" && mode != "post_message") || state.size() < 32 ||
	    state.size() > 512 ||
	    state.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
	        std::string::npos)
		invalid();
	auto intent = lapilli::json::stringify(
	    Json::array({id, ip, project, binding.at("origin"), binding.at("codeChallenge"), p.at("target"), mode, state}));
	auto &redis = d.sessions.redis();
	std::string prefix = "composite:device:proof:";
	if (begin) {
		auto challenge = base64url_encode(random_bytes(32));
		redis.set_ex(prefix + challenge, intent, 60);
		return Json{{"challenge", challenge}};
	}
	auto challenge = text(p, "challenge"), sig = text(p, "signature");
	if (challenge.size() != 43 || sig.size() != 86 ||
	    challenge.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
	        std::string::npos ||
	    redis.getdel(prefix + challenge) != intent)
		invalid();
	auto rows = d.db.query("SELECT user_id,proof_public_key,authentication,auth_epoch FROM device_credentials WHERE "
	                       "id=$1 AND proof_ip_tag=$2 AND proof_project=$3 AND revoked_at IS NULL AND expires_at>now() "
	                       "AND client_kind='browser' AND token_key_id=$4",
	                       {id, ip, project, d.config.device_keys->id});
	if (rows.empty())
		invalid();
	const auto &r = rows.rows.front();
	if (!r[1] || !r[2] || !r[3])
		invalid();
	verify_signature(*r[1], challenge, sig);
	auto auth = lapilli::json::try_parse(*r[2]);
	if (!auth || !core::jwt::is_authentication_evidence(*auth))
		invalid();
	return Json{{"userId", *r[0]}, {"deviceId", id}, {"authentication", *auth}, {"authEpoch", core::require_integer<std::int64_t>(*r[3])}};
}
} // namespace cr::app::device_proof

// Domain: authentication
// app/mfa の外部に繋がない部分: TOTP (RFC 6238 の SHA-1 の値)、provisioning URI・mfaSnapshot (Node 22 の結果と一致)、
// 要素の一覧、parseMfaInput。

#include "app/mfa.hpp"
#include "app/user_session.hpp"
#include "lapilli/test/check.hpp"

#include <string>

using cr::app::Json;
namespace app = cr::app;

namespace {

// RFC 6238 付録 B の鍵 "12345678901234567890" を base32 にしたもの。
const std::string rfc_secret = "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ";

bool throws_400(const Json& body) {
	try {
		(void)app::parse_mfa_input(body);
	} catch (const app::AppError& e) {
		return e.status() == 400 && std::string(e.what()) == "Invalid MFA request";
	}
	return false;
}

} // namespace

LAPILLI_TEST("TOTP: RFC 6238 SHA-1 values (6 digits), the +-1 window and replay protection") {
	LAPILLI_CHECK(app::totp_code_at(rfc_secret, 1) == "287082");
	LAPILLI_CHECK(app::totp_code_at(rfc_secret, 37037036) == "081804");
	LAPILLI_CHECK(app::totp_code_at(rfc_secret, 41152263) == "005924");
	LAPILLI_CHECK(app::verify_totp_step(rfc_secret, "287082", -1, 59000) == std::optional<std::int64_t>(1));
	LAPILLI_CHECK(app::verify_totp_step(rfc_secret, "005924", -1, 1234567890000) == std::optional<std::int64_t>(41152263));
	// 前後 1 step は通る、2 step 離れると通らない。
	LAPILLI_CHECK(app::verify_totp_step(rfc_secret, "005924", -1, 1234567890000 + 30000).has_value());
	LAPILLI_CHECK(!app::verify_totp_step(rfc_secret, "005924", -1, 1234567890000 + 60000).has_value());
	// 使った step 以前は通らない。
	LAPILLI_CHECK(!app::verify_totp_step(rfc_secret, "005924", 41152263, 1234567890000).has_value());
	LAPILLI_CHECK(!app::verify_totp_step(rfc_secret, "05924", -1, 1234567890000).has_value());
	LAPILLI_CHECK(!app::verify_totp_step(rfc_secret, "00592a", -1, 1234567890000).has_value());
	bool threw = false;
	try {
		(void)app::verify_totp_step("lowercase-not-base32-0000000000", "005924", -1, 0);
	} catch (const std::runtime_error&) {
		threw = true;
	}
	LAPILLI_CHECK(threw);
}

LAPILLI_TEST("TOTP: new secrets are 32 base32 characters and usable") {
	const std::string s = app::new_totp_secret();
	LAPILLI_CHECK_EQ(s.size(), std::size_t(32));
	LAPILLI_CHECK(s != app::new_totp_secret());
	LAPILLI_CHECK(app::verify_totp_step(s, app::totp_code_at(s, 100), -1, 100 * 30000).has_value());
}

LAPILLI_TEST("provisioning URI matches Node (label encoding, ':' replaced)") {
	LAPILLI_CHECK(app::totp_provisioning_uri(rfc_secret, "a:b@\xe4\xbe\x8b.jp ?&") ==
	              "otpauth://totp/Cernere%3Aa%20b%40%E4%BE%8B.jp%20%3F%26?secret=GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ"
	              "&issuer=Cernere&algorithm=SHA1&digits=6&period=30");
}

LAPILLI_TEST("mfaSnapshot matches Node's sha256(JSON.stringify([...]))") {
	app::MfaUser u;
	u.password_hash = "$2b$04$hash";
	u.email = "a@example.com";
	u.mfa_enabled = true;
	u.mfa_methods = Json::array({"totp", "email"});
	u.totp_enabled = true;
	u.totp_secret = "v1:x:y:z";
	u.mfa_revision = 3;
	LAPILLI_CHECK(app::mfa_snapshot(u) == "21c56a8700798e30ee9bc21def2dc83003bfe8d0d8cd215f5a5971e30ba37fee");
	app::MfaUser empty;
	LAPILLI_CHECK(app::mfa_snapshot(empty) == "7a654ad6bd78802b74efbaef8ca753fc4bcf867528784a9e5e243a62d8af473f");
	app::MfaUser odd;
	odd.email = "\xe6\x97\xa5\xe6\x9c\xac\x01\"x";
	odd.mfa_methods = Json::array({"legacy", Json{{"k", 1}}});
	LAPILLI_CHECK(app::mfa_snapshot(odd) == "86b1d01dff6b979e9d0922e27133986121c33c5dd01e323c6c5b84179c76ca3a");
}

LAPILLI_TEST("enabled methods need the configured list and the factor's data") {
	app::MfaUser u;
	u.mfa_methods = Json::array({"totp", "email", "sms"});
	LAPILLI_CHECK(app::enabled_mfa_methods(u).empty());
	u.totp_enabled = true;
	u.totp_secret = "v1:a:b:c";
	u.email = "a@example.com";
	LAPILLI_CHECK((app::enabled_mfa_methods(u) == std::vector<std::string>{"totp"}));
	// 前に登録したメールの要素は、保存されていても使わない。
	u.mfa_methods = Json::array({"email"});
	LAPILLI_CHECK(app::enabled_mfa_methods(u).empty());
}

LAPILLI_TEST("parseMfaInput is strict like the zod schema") {
	LAPILLI_CHECK(!throws_400(Json::object()));
	LAPILLI_CHECK(!throws_400(Json{{"mfaToken", "t"}, {"method", "totp"}, {"code", "123456"}}));
	LAPILLI_CHECK(throws_400(Json::array()));
	LAPILLI_CHECK(throws_400(Json(nullptr)));
	LAPILLI_CHECK(throws_400(Json{{"extra", 1}}));
	LAPILLI_CHECK(throws_400(Json{{"method", "sms"}}));
	LAPILLI_CHECK(throws_400(Json{{"method", "email"}}));
	LAPILLI_CHECK(throws_400(Json{{"code", 123456}}));
	LAPILLI_CHECK(throws_400(Json{{"code", std::string(33, '1')}}));
	LAPILLI_CHECK(throws_400(Json{{"mfaToken", nullptr}}));
	LAPILLI_CHECK(!throws_400(Json{{"password", std::string(1024, 'p')}}));
	LAPILLI_CHECK(throws_400(Json{{"password", std::string(1025, 'p')}}));
}

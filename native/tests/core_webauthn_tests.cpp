// Domain: authentication
#include "core/webauthn.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/test/check.hpp"
#include "webauthn_samples.hpp"

using namespace cr::core::webauthn;
namespace {
bool rejected(auto fn) {
	try {
		fn();
	} catch (const Invalid &) {
		return true;
	}
	return false;
}
} // namespace
LAPILLI_TEST("Node credentials: none and self-packed, COSE, counter and signed frame context") {
	const auto samples = lapilli::json::parse(webauthn_samples);
	for (const auto &s : samples) {
		Context c{s.at("challenge").get<std::string>(), "localhost", {"http://localhost:5173"}, {}, false};
		for (auto fmt : {"none", "packed"}) {
			auto cred = registration(s.at(fmt), c);
			LAPILLI_CHECK(cred.id == s.at(fmt).at("id").get<std::string>());
			LAPILLI_CHECK(lapilli::crypto::base64url_encode(cred.cose) == s.at("cose").get<std::string>());
			LAPILLI_CHECK(cred.multi && cred.backed_up && cred.counter == 0);
			LAPILLI_CHECK(cred.aaguid == "00000000-0000-0000-0000-000000000000");
			LAPILLI_CHECK(assertion(s.at("assertion"), c, cred.cose, 0) == 1);
			LAPILLI_CHECK(rejected([&] { assertion(s.at("assertion"), c, cred.cose, 1); }));
			auto frame = c;
			LAPILLI_CHECK(rejected([&] { assertion(s.at("framed"), frame, cred.cose, 1); }));
			frame.frames = {"https://example.org"};
			LAPILLI_CHECK(assertion(s.at("framed"), frame, cred.cose, 1) == 2);
			frame.origins = {"https://example.org"};
			LAPILLI_CHECK(rejected([&] { assertion(s.at("framed"), frame, cred.cose, 1); }));
		}
		LAPILLI_CHECK(rejected([&] { registration(s.at("other"), c); }));
		c.rp = "example.org";
		LAPILLI_CHECK(rejected([&] { registration(s.at("none"), c); }));
	}
}

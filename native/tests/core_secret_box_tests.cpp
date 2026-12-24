// Domain: authentication
// core/secret_box: server/src/lib/crypto/secret-box.ts と同じ形 (golden は Node 22 の encryptSecret で作った)。

#include "core/secret_box.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/test/check.hpp"

#include <map>
#include <string>
#include <vector>

namespace sb = cr::core::secret_box;

namespace {

const char* hex_key = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";

sb::Key key() { return *sb::decode_key(hex_key); }

struct Golden {
	std::string plaintext;
	const char* stored;
};

const std::vector<Golden> node_vectors = {
	{"", "v1:-581yS5-ejXAmTF_:JZd1lDbuKXNuCrm4V7IqPA:"},
	{"hello", "v1:e6AxVVhH3RycUlA3:J7ms3-T36P1gkxuzRz7Vkg:3wUGWak"},
	{"\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xae\xe7\xa7\x98\xe5\xaf\x86 \xe2\x9c\x93",
	 "v1:SLBxCsORHc3rt_dq:dGD2KFT84L0hHqZ5hQyt9w:oGXG9WvbqfYumtNq9pekb1Sdu5s1Aw"},
	{std::string(100, 'x'),
	 "v1:5SAQowB1a-Db8dyM:DCa8KMRxt1_lrB3uQLStMw:5r_wV2Iq5Jp0ZbJ-fRXMY5LQDRM6iwr7Q9Jd8NQLWE1Ldu6symEKJpi6E8Dx8nwZTt-"
	 "yxTZgvhJlX0nLPNdCpoCgEfAcvS3Y2HU-aI0B2zXSgNx9k1oSonH6SvcxWoZ855Wd5A"},
};

bool throws_box(const std::string& stored) {
	try {
		(void)sb::decrypt(key(), stored);
	} catch (const sb::SecretBoxError&) {
		return true;
	}
	return false;
}

} // namespace

LAPILLI_TEST("decrypts ciphertext produced by Node encryptSecret") {
	for (const auto& g : node_vectors) LAPILLI_CHECK(sb::decrypt(key(), g.stored) == g.plaintext);
}

LAPILLI_TEST("encrypt round-trips and uses a fresh iv") {
	for (const auto& g : node_vectors) {
		const auto a = sb::encrypt(key(), g.plaintext);
		const auto b = sb::encrypt(key(), g.plaintext);
		LAPILLI_CHECK(a != b);
		LAPILLI_CHECK(sb::is_encrypted(a));
		LAPILLI_CHECK(sb::decrypt(key(), a) == g.plaintext);
	}
}

LAPILLI_TEST("values without the v1 prefix are legacy plaintext") {
	LAPILLI_CHECK(sb::decrypt(key(), "plain-secret") == "plain-secret");
	LAPILLI_CHECK(sb::decrypt(key(), "") == "");
	LAPILLI_CHECK(!sb::is_encrypted("v2:a:b:c"));
}

LAPILLI_TEST("tampering, a wrong key and malformed values throw") {
	std::string bad = node_vectors[1].stored;
	bad.back() = bad.back() == 'k' ? 'l' : 'k';
	LAPILLI_CHECK(throws_box(bad));
	LAPILLI_CHECK(throws_box("v1:e6AxVVhH3RycUlA3:J7ms3-T36P1gkxuzRz7Vkg"));          // 3 つしかない
	LAPILLI_CHECK(throws_box("v1:e6AxVVhH3RycUlA3:J7ms3-T36P1gkxuzRz7Vkg:3wUGWak:x")); // 5 つ
	LAPILLI_CHECK(throws_box("v1:e6AxVVhH3RycUlA3:J7ms3-T36P1gkxuz:3wUGWak"));        // tag が 16 バイトでない
	LAPILLI_CHECK(throws_box("v1:e6Ax:J7ms3-T36P1gkxuzRz7Vkg:3wUGWak"));              // iv が 12 バイトでない
	LAPILLI_CHECK(throws_box("v1:e6AxVVhH3RycUlA3:J7ms3-T36P1gkxuzRz7Vkg:!!"));       // base64url でない
	const auto other = *sb::decode_key(std::string(32, 'k'));
	bool threw = false;
	try {
		(void)sb::decrypt(other, node_vectors[1].stored);
	} catch (const sb::SecretBoxError&) {
		threw = true;
	}
	LAPILLI_CHECK(threw);
}

LAPILLI_TEST("key decoding accepts hex, base64, base64url and raw 32 bytes") {
	const std::string raw = key().bytes;
	LAPILLI_CHECK(sb::decode_key(hex_key)->bytes == raw);
	LAPILLI_CHECK(sb::decode_key(std::string("  ") + hex_key + "\n")->bytes == raw);
	LAPILLI_CHECK(sb::decode_key(lapilli::crypto::base64_encode(raw))->bytes == raw);
	LAPILLI_CHECK(sb::decode_key(lapilli::crypto::base64url_encode(raw))->bytes == raw);
	LAPILLI_CHECK(sb::decode_key("0123456789abcdef0123456789abcdef")->bytes == "0123456789abcdef0123456789abcdef");
	LAPILLI_CHECK(!sb::decode_key("short").has_value());
	LAPILLI_CHECK(!sb::decode_key(std::string(33, 'a')).has_value());
}

LAPILLI_TEST("load_key: unset is nullopt, invalid is a ConfigError") {
	std::map<std::string, std::string> vars;
	auto env = [&](const std::string& k) -> std::optional<std::string> {
		auto it = vars.find(k);
		return it == vars.end() ? std::nullopt : std::optional<std::string>(it->second);
	};
	LAPILLI_CHECK(!sb::load_key(env).has_value());
	vars["CERNERE_SECRET_KEY"] = "";
	LAPILLI_CHECK(!sb::load_key(env).has_value());
	vars["CERNERE_SECRET_KEY"] = hex_key;
	LAPILLI_CHECK(sb::load_key(env)->bytes == key().bytes);
	vars["CERNERE_SECRET_KEY"] = "too-short";
	bool threw = false;
	try {
		(void)sb::load_key(env);
	} catch (const cr::core::ConfigError&) {
		threw = true;
	}
	LAPILLI_CHECK(threw);
}


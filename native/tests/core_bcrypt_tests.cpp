// Domain: authentication
// core/bcrypt: bcryptjs 3.0.3 の hashSync(password, salt) と同じ結果 (golden は Node 22 で作った)。

#include "core/bcrypt.hpp"
#include "lapilli/test/check.hpp"

#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace bcrypt = cr::core::bcrypt;

namespace {

struct Vector {
	const char* password;
	const char* salt;
	const char* expected;
};

// 空・ASCII・UTF-8・71/72/73 バイト・200 バイト・Latin-1 を、$2a$ / $2b$ / $2y$ と非正準な salt 末尾 ('v') で。
const std::vector<Vector> node_vectors = {
	{"", "$2b$04$abcdefghijklmnopqrstuu", "$2b$04$abcdefghijklmnopqrstuubyCG3zY1GIXMyxfivm.ClDiInHzxjiq"},
	{"password", "$2b$04$abcdefghijklmnopqrstuu", "$2b$04$abcdefghijklmnopqrstuughE8Ev8uGFaUgY2cNEySvxngrb/Jzdm"},
	{"Alice \xe6""\x97""\xa5""\xe6""\x9c""\xac"" \xe3""\x83""\x91""\xe3""\x82""\xb9""\xe3""\x83""\xaf""\xe3""\x83""\xbc""\xe3""\x83""\x89""", "$2b$04$abcdefghijklmnopqrstuu", "$2b$04$abcdefghijklmnopqrstuu3.a6Zj4TUMhki8.LiXPxQWTlj9DhXim"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2b$04$abcdefghijklmnopqrstuu", "$2b$04$abcdefghijklmnopqrstuuMCu.k1vM/ywQwiONaEn3oEMlZoCVBd6"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2b$04$abcdefghijklmnopqrstuu", "$2b$04$abcdefghijklmnopqrstuuBzzIgyKkz7xMWYSzkIjUSnxEQFQ0WNe"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2b$04$abcdefghijklmnopqrstuu", "$2b$04$abcdefghijklmnopqrstuuBzzIgyKkz7xMWYSzkIjUSnxEQFQ0WNe"},
	{"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", "$2b$04$abcdefghijklmnopqrstuu", "$2b$04$abcdefghijklmnopqrstuuUJf9qAIqFFWObw4K4AvdtuO.PaE5J/W"},
	{"\xc3""\xbf""\xc3""\xa9""x", "$2b$04$abcdefghijklmnopqrstuu", "$2b$04$abcdefghijklmnopqrstuuB7iHKNyr9LpWE4VdAf03OOycbUZe7DS"},
	{"", "$2a$05$abcdefghijklmnopqrstuu", "$2a$05$abcdefghijklmnopqrstuu0oImNDIy4flhldV9YqunRgBAePKmw7m"},
	{"password", "$2a$05$abcdefghijklmnopqrstuu", "$2a$05$abcdefghijklmnopqrstuuWG29KuyeAicPCJODk1zjyGvyQUU2awu"},
	{"Alice \xe6""\x97""\xa5""\xe6""\x9c""\xac"" \xe3""\x83""\x91""\xe3""\x82""\xb9""\xe3""\x83""\xaf""\xe3""\x83""\xbc""\xe3""\x83""\x89""", "$2a$05$abcdefghijklmnopqrstuu", "$2a$05$abcdefghijklmnopqrstuubLT8H0Q.HAoo6qjYtm8ArWYIfDZUMeC"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2a$05$abcdefghijklmnopqrstuu", "$2a$05$abcdefghijklmnopqrstuuldF68XqW1jV1pTkp5QRjAP2izYsMp1u"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2a$05$abcdefghijklmnopqrstuu", "$2a$05$abcdefghijklmnopqrstuuGUnCqbfgs3htOkLrFduUjAyLBw1Rq/u"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2a$05$abcdefghijklmnopqrstuu", "$2a$05$abcdefghijklmnopqrstuuGUnCqbfgs3htOkLrFduUjAyLBw1Rq/u"},
	{"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", "$2a$05$abcdefghijklmnopqrstuu", "$2a$05$abcdefghijklmnopqrstuuANo2D/0RygHrRNJnDB9bVrQ6P0Ljn/a"},
	{"\xc3""\xbf""\xc3""\xa9""x", "$2a$05$abcdefghijklmnopqrstuu", "$2a$05$abcdefghijklmnopqrstuu/ArD9mQpwxkKFEV/7QXNg3jXbWl17te"},
	{"", "$2y$04$ABCDEFGHIJKLMNOPQRSTUV", "$2y$04$ABCDEFGHIJKLMNOPQRSTUOQXrR54sHYtWeo.g/.iX7aF.ndinWw3q"},
	{"password", "$2y$04$ABCDEFGHIJKLMNOPQRSTUV", "$2y$04$ABCDEFGHIJKLMNOPQRSTUObWrtLCUg22jMMD0jYvCswL1JJ1/nnIS"},
	{"Alice \xe6""\x97""\xa5""\xe6""\x9c""\xac"" \xe3""\x83""\x91""\xe3""\x82""\xb9""\xe3""\x83""\xaf""\xe3""\x83""\xbc""\xe3""\x83""\x89""", "$2y$04$ABCDEFGHIJKLMNOPQRSTUV", "$2y$04$ABCDEFGHIJKLMNOPQRSTUOHEywN98RRrEKwvAoXZw/Rta5GTBlclm"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2y$04$ABCDEFGHIJKLMNOPQRSTUV", "$2y$04$ABCDEFGHIJKLMNOPQRSTUOiOujI6oBzrTzZwGAx9vx7lgHXPu3xU."},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2y$04$ABCDEFGHIJKLMNOPQRSTUV", "$2y$04$ABCDEFGHIJKLMNOPQRSTUOuYy8StjgsgZTtVmDTnp7M4ztfhhHnBe"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2y$04$ABCDEFGHIJKLMNOPQRSTUV", "$2y$04$ABCDEFGHIJKLMNOPQRSTUOuYy8StjgsgZTtVmDTnp7M4ztfhhHnBe"},
	{"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", "$2y$04$ABCDEFGHIJKLMNOPQRSTUV", "$2y$04$ABCDEFGHIJKLMNOPQRSTUO0xHT5.uoAYHbW97qYIKz47CidZpaa5G"},
	{"\xc3""\xbf""\xc3""\xa9""x", "$2y$04$ABCDEFGHIJKLMNOPQRSTUV", "$2y$04$ABCDEFGHIJKLMNOPQRSTUOrEaMvzx5zMSn9OEDjiCnI8Xa0Vi8nVa"},
	{"", "$2b$04$abcdefghijklmnopqrstuv", "$2b$04$abcdefghijklmnopqrstuubyCG3zY1GIXMyxfivm.ClDiInHzxjiq"},
	{"password", "$2b$04$abcdefghijklmnopqrstuv", "$2b$04$abcdefghijklmnopqrstuughE8Ev8uGFaUgY2cNEySvxngrb/Jzdm"},
	{"Alice \xe6""\x97""\xa5""\xe6""\x9c""\xac"" \xe3""\x83""\x91""\xe3""\x82""\xb9""\xe3""\x83""\xaf""\xe3""\x83""\xbc""\xe3""\x83""\x89""", "$2b$04$abcdefghijklmnopqrstuv", "$2b$04$abcdefghijklmnopqrstuu3.a6Zj4TUMhki8.LiXPxQWTlj9DhXim"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2b$04$abcdefghijklmnopqrstuv", "$2b$04$abcdefghijklmnopqrstuuMCu.k1vM/ywQwiONaEn3oEMlZoCVBd6"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2b$04$abcdefghijklmnopqrstuv", "$2b$04$abcdefghijklmnopqrstuuBzzIgyKkz7xMWYSzkIjUSnxEQFQ0WNe"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2b$04$abcdefghijklmnopqrstuv", "$2b$04$abcdefghijklmnopqrstuuBzzIgyKkz7xMWYSzkIjUSnxEQFQ0WNe"},
	{"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", "$2b$04$abcdefghijklmnopqrstuv", "$2b$04$abcdefghijklmnopqrstuuUJf9qAIqFFWObw4K4AvdtuO.PaE5J/W"},
	{"\xc3""\xbf""\xc3""\xa9""x", "$2b$04$abcdefghijklmnopqrstuv", "$2b$04$abcdefghijklmnopqrstuuB7iHKNyr9LpWE4VdAf03OOycbUZe7DS"},
	{"", "$2b$04$..............................", "$2b$04$......................w74bL5gU7LSJClZClCa.Pkz14aTv/XO"},
	{"password", "$2b$04$..............................", "$2b$04$......................LAtw7/ohmmBAhnXqmkuIz83Rl5Qdjhm"},
	{"Alice \xe6""\x97""\xa5""\xe6""\x9c""\xac"" \xe3""\x83""\x91""\xe3""\x82""\xb9""\xe3""\x83""\xaf""\xe3""\x83""\xbc""\xe3""\x83""\x89""", "$2b$04$..............................", "$2b$04$......................gj.hQ1o2lW2DZftXh2pZJ75d1PR6mhe"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2b$04$..............................", "$2b$04$......................OKajFstSaQgvFOLFT26yIEg4fPr47jO"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2b$04$..............................", "$2b$04$......................UaUp2CqHXn14N7RprrzoDsNv91ahi36"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2b$04$..............................", "$2b$04$......................UaUp2CqHXn14N7RprrzoDsNv91ahi36"},
	{"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", "$2b$04$..............................", "$2b$04$......................0qPXmQ26EB4Tbd0tLFBUuCnE8YT4Mwi"},
	{"\xc3""\xbf""\xc3""\xa9""x", "$2b$04$..............................", "$2b$04$......................bYP0Vk3fvJUGaONt6glDBy8nPL25dyy"},
	{"", "$2b$06$0123456789./ABCDEFGHIJ", "$2b$06$0123456789./ABCDEFGHI.vZw50ddW9vg.ytOJirL.25R9tcF9T/u"},
	{"password", "$2b$06$0123456789./ABCDEFGHIJ", "$2b$06$0123456789./ABCDEFGHI.OUlo6qhbgizl4HOTJSuzmaj9tpj9FvK"},
	{"Alice \xe6""\x97""\xa5""\xe6""\x9c""\xac"" \xe3""\x83""\x91""\xe3""\x82""\xb9""\xe3""\x83""\xaf""\xe3""\x83""\xbc""\xe3""\x83""\x89""", "$2b$06$0123456789./ABCDEFGHIJ", "$2b$06$0123456789./ABCDEFGHI.qAFcLNErxEQYpl8o3Z9jUfQamGBow.y"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2b$06$0123456789./ABCDEFGHIJ", "$2b$06$0123456789./ABCDEFGHI.c8lwODXhOcTZGnc3/QyfZlsOdoltnny"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2b$06$0123456789./ABCDEFGHIJ", "$2b$06$0123456789./ABCDEFGHI.JEdvVLnbqlUvzfeErPbiohmmgSdGCIm"},
	{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "$2b$06$0123456789./ABCDEFGHIJ", "$2b$06$0123456789./ABCDEFGHI.JEdvVLnbqlUvzfeErPbiohmmgSdGCIm"},
	{"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", "$2b$06$0123456789./ABCDEFGHIJ", "$2b$06$0123456789./ABCDEFGHI.vg7CvWHYHNn3h.CkzNqgo8pBswCnOPy"},
	{"\xc3""\xbf""\xc3""\xa9""x", "$2b$06$0123456789./ABCDEFGHIJ", "$2b$06$0123456789./ABCDEFGHI.xfhOsAnKa/m3OimsajdLLNwd3ZVaOXK"},
};

} // namespace

LAPILLI_TEST("hash_with_salt matches bcryptjs for every vector") {
	for (const auto& v : node_vectors) {
		LAPILLI_CHECK_EQ(bcrypt::hash_with_salt(v.password, v.salt), std::string(v.expected));
		LAPILLI_CHECK(bcrypt::compare(v.password, v.expected));
	}
}

LAPILLI_TEST("compare rejects wrong passwords and malformed hashes") {
	const std::string h = node_vectors[1].expected; // "password", $2b$04$
	LAPILLI_CHECK(bcrypt::compare("password", h));
	LAPILLI_CHECK(!bcrypt::compare("Password", h));
	LAPILLI_CHECK(!bcrypt::compare("", h));
	LAPILLI_CHECK(!bcrypt::compare("password", h.substr(0, 59)));
	LAPILLI_CHECK(!bcrypt::compare("password", h + "x"));
	LAPILLI_CHECK(!bcrypt::compare("password", ""));
	std::string tampered = h;
	tampered[40] = tampered[40] == 'A' ? 'B' : 'A';
	LAPILLI_CHECK(!bcrypt::compare("password", tampered));
	std::string bad_cost = h;
	bad_cost[4] = '9';
	bad_cost[5] = '9';
	LAPILLI_CHECK(!bcrypt::compare("password", bad_cost));
	std::string bad_version = h;
	bad_version[2] = 'x';
	LAPILLI_CHECK(!bcrypt::compare("password", bad_version));
}

LAPILLI_TEST("differences from bcryptjs are on the safe side") {
	// 版なし "$2$" は扱わない (bcryptjs は "$2$04$abcdefghijklmnopqrstuuHq1QFV79p.2gtAgWqpJyLiGrJ/Z2Fza" を作る)。
	LAPILLI_CHECK(!bcrypt::compare("password", "$2$04$abcdefghijklmnopqrstuuHq1QFV79p.2gtAgWqpJyLiGrJ/Z2Fza"));
	// NUL を含むパスワード。
	const std::string with_nul("pass\0word", 9);
	bool threw = false;
	try {
		bcrypt::hash(with_nul, 4);
	} catch (const bcrypt::BcryptError&) {
		threw = true;
	}
	LAPILLI_CHECK(threw);
	LAPILLI_CHECK(!bcrypt::compare(with_nul, node_vectors[1].expected));
	LAPILLI_CHECK(!bcrypt::compare("pass", bcrypt::hash("pass", 4).replace(0, 4, "$3b$")));
}

LAPILLI_TEST("hash makes a fresh $2b$ salt and clamps rounds like bcryptjs") {
	const std::string a = bcrypt::hash("secret", 4);
	const std::string b = bcrypt::hash("secret", 4);
	LAPILLI_CHECK_EQ(a.size(), std::size_t{60});
	LAPILLI_CHECK_EQ(a.substr(0, 7), std::string("$2b$04$"));
	LAPILLI_CHECK(a != b);
	LAPILLI_CHECK(bcrypt::compare("secret", a));
	LAPILLI_CHECK(bcrypt::compare("secret", b));
	LAPILLI_CHECK_EQ(bcrypt::hash("x", 1).substr(0, 7), std::string("$2b$04$"));
	LAPILLI_CHECK_EQ(bcrypt::hash("x").substr(0, 7), std::string("$2b$12$"));
}

LAPILLI_TEST("compare is safe to call from several threads") {
	std::vector<std::thread> threads;
	std::vector<int> ok(8, 0);
	for (int t = 0; t < 8; ++t) {
		threads.emplace_back([&, t] {
			for (const auto& v : node_vectors) ok[t] += bcrypt::compare(v.password, v.expected) ? 1 : 0;
		});
	}
	for (auto& th : threads) th.join();
	for (int n : ok) LAPILLI_CHECK(std::cmp_equal(n, node_vectors.size()));
}

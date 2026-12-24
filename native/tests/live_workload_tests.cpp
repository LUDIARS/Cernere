// Domain: workload-authority
// workload の権限を端から端まで (実際の Postgres / Redis、127.0.0.1 の TLS の待受)。
// server/tests/workload/ の admin・authority・http・listener の振る舞いを移した。

#include <boost/beast/ssl.hpp>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <cstdio>
#include <unistd.h>

#include "app/auth_http.hpp"
#include "app/workload.hpp"
#include "core/openssl_bytes.hpp"
#include "lapilli/fs.hpp"
#include "live_world.hpp"
#include "sample_data.hpp"

using namespace cr;
using namespace cr::test;

static const test::RequireEnv require_env{"CR_TEST_DATABASE_URL", "CR_TEST_REDIS_URL", "CR_MIGRATIONS_DIR"};

namespace {

/** テストの間だけの、自己署名の証明書と秘密鍵。 */
struct Certificate {
	std::filesystem::path dir;
	std::string cert, key;
	explicit Certificate(const std::string& private_pem) {
		auto name = lapilli::fs::to_utf8(std::filesystem::temp_directory_path() / "cernere-tls-XXXXXX");
		if (::mkdtemp(name.data()) == nullptr) throw std::runtime_error("mkdtemp failed");
		dir = lapilli::fs::from_utf8(name);
		cert = lapilli::fs::to_utf8(dir / "cert.pem");
		key = lapilli::fs::to_utf8(dir / "key.pem");
		const std::unique_ptr<BIO, decltype(&BIO_free_all)> in(BIO_new_mem_buf(private_pem.data(), core::openssl_length(private_pem)), &BIO_free_all);
		const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> pkey(PEM_read_bio_PrivateKey(in.get(), nullptr, nullptr, nullptr), &EVP_PKEY_free);
		const std::unique_ptr<X509, decltype(&X509_free)> x509(X509_new(), &X509_free);
		X509_set_version(x509.get(), 2);
		ASN1_INTEGER_set(X509_get_serialNumber(x509.get()), 1);
		X509_gmtime_adj(X509_getm_notBefore(x509.get()), -60);
		X509_gmtime_adj(X509_getm_notAfter(x509.get()), 3600);
		X509_set_pubkey(x509.get(), pkey.get());
		auto* subject = X509_get_subject_name(x509.get());
		X509_NAME_add_entry_by_txt(subject, "CN", MBSTRING_ASC, core::openssl_bytes(std::string_view("localhost")), -1, -1, 0);
		X509_set_issuer_name(x509.get(), subject);
		if (X509_sign(x509.get(), pkey.get(), EVP_sha256()) == 0) throw std::runtime_error("self-signed certificate failed");
		const std::unique_ptr<FILE, int (*)(FILE*)> cert_file(std::fopen(cert.c_str(), "w"), &std::fclose), key_file(std::fopen(key.c_str(), "w"), &std::fclose);
		PEM_write_X509(cert_file.get(), x509.get());
		std::fputs(private_pem.c_str(), key_file.get());
	}
	~Certificate() {
		std::error_code ignored;
		for (const auto& file : {cert, key}) std::filesystem::remove(file, ignored);
		std::filesystem::remove(dir, ignored);
	}
};

struct Tls {
	Certificate certificate;
	std::unique_ptr<app::workload::WorkloadListener> listener;
	unsigned short port = 0;
	explicit Tls(World& w) : certificate(w.key.private_pem()) {
		w.config.workload_tls = app::WorkloadTls{certificate.cert, certificate.key, 1};
		listener = std::make_unique<app::workload::WorkloadListener>(w.db, *w.sessions, w.config);
		port = listener->listen("127.0.0.1", 0);
		listener->start();
	}
};
Tls& tls() {
	static Tls t(world());
	return t;
}

struct TlsReply {
	int status = 0;
	Json body;
	std::string cache_control;
};

/** 証明書を確かめて TLS で送る。max_version は使う TLS の上限。 */
class TlsClient {
public:
	explicit TlsClient(int max_version = TLS1_3_VERSION) : context_(asio::ssl::context::tls_client) {
		context_.load_verify_file(tls().certificate.cert);
		context_.set_verify_mode(asio::ssl::verify_peer);
		SSL_CTX_set_min_proto_version(context_.native_handle(), TLS1_VERSION);
		SSL_CTX_set_max_proto_version(context_.native_handle(), max_version);
		SSL_CTX_set_security_level(context_.native_handle(), max_version < TLS1_2_VERSION ? 0 : 1);
		stream_.emplace(io_, context_);
		beast::get_lowest_layer(*stream_).connect({asio::ip::make_address("127.0.0.1"), tls().port});
		stream_->handshake(asio::ssl::stream_base::client);
	}
	TlsReply send(const std::string& path, const std::string& body, const std::string& type = "application/json", http::verb verb = http::verb::post,
	              const Headers& headers = {}) {
		http::request<http::string_body> req{verb, path, 11};
		req.set(http::field::host, "localhost");
		req.set(http::field::content_type, type);
		for (const auto& [name, value] : headers) req.set(name, value);
		req.body() = body;
		req.prepare_payload();
		http::write(*stream_, req);
		http::response<http::string_body> raw;
		http::read(*stream_, buffer_, raw);
		return {static_cast<int>(raw.result_int()), lapilli::json::try_parse(raw.body()).value_or(Json()), std::string(raw["Cache-Control"])};
	}

private:
	asio::io_context io_;
	asio::ssl::context context_;
	std::optional<asio::ssl::stream<beast::tcp_stream>> stream_;
	beast::flat_buffer buffer_;
};

TlsReply post(const std::string& path, const Json& body) { return TlsClient().send(path, lapilli::json::stringify(body)); }

const std::string site_a = "site-a/excubitor", site_b = "site-b/excubitor";

Json command(const std::string& action, const Json& payload, const std::string& actor = admin) { return world().command(actor, "workload_authority", action, payload); }
std::string refused(const std::string& action, const Json& payload, const std::string& actor = admin) {
	return refusal([&] { command(action, payload, actor); });
}

/** 登録し直した 2 つの workload と vault の許可。 */
struct Pair {
	Json a, b;
	std::string grant;
	Json issue, check;
	Pair() {
		world().db.exec_script("TRUNCATE workload_principals CASCADE");
		world().redis.command({"FLUSHDB"});
		const std::string pem = cr::test::sample_data("workload_samples.json").at("registrations").at(0).at("payload").at("publicKeyPem").get<std::string>();
		a = command("register", Json{{"id", site_a}, {"publicKeyPem", pem}});
		b = command("register", Json{{"id", site_b}, {"publicKeyPem", pem}});
		grant = command("grant", Json{{"subject", site_a}, {"audience", site_b}, {"action", "vault"}, {"resource", "service:concordia"}, {"keys", {"KEY_B", "KEY_A"}}}).at("id");
		issue = Json{{"client_id", a.at("client_id")}, {"client_secret", a.at("client_secret")}, {"audience", site_b}, {"action", "vault"}, {"resource", "service:concordia"}};
		check = Json{{"client_id", b.at("client_id")}, {"client_secret", b.at("client_secret")}, {"audience", site_b}, {"token", ""}};
	}
	TlsReply introspect(const std::string& token) {
		check["token"] = token;
		return post("/api/workload/introspect", check);
	}
	std::string token() { return post("/api/workload/token", issue).body.at("access_token"); }
};

} // namespace

World& test::world() {
	static World w([](World& w) { app::workload::register_commands(*w.dispatcher); });
	return w;
}

LAPILLI_TEST("管理は system admin だけ。秘密は登録の応答だけに出る") {
	for (const auto& [action, payload] : {std::pair<std::string, Json>{"register", Json::object()}, {"grant", Json::object()}, {"revoke_key", Json::object()}}) {
		LAPILLI_CHECK_EQ(refused(action, payload, alice), std::string("403 System admin required"));
	}
	const Pair p;
	const auto secret = p.a.at("client_secret").get<std::string>();
	LAPILLI_CHECK_EQ(secret.size(), std::size_t{43});
	const auto rows = world().db.query("SELECT client_id::text, client_secret_hash, (SELECT id::text FROM workload_keys WHERE subject = p.id) FROM workload_principals p WHERE id = $1", {site_a});
	LAPILLI_CHECK(rows.rows[0][0] == p.a.at("client_id").get<std::string>() && rows.rows[0][2] == p.a.at("key_id").get<std::string>());
	LAPILLI_CHECK(rows.rows[0][1]->starts_with("$2") && rows.rows[0][1]->find(secret) == std::string::npos);
	const auto logs = world().db.query("SELECT DISTINCT params::text FROM operation_logs WHERE method LIKE 'Workload_authority.%'");
	LAPILLI_CHECK(logs.size() == 1 && (lapilli::json::parse(*logs.rows[0][0]) == Json{{"redacted", true}}));

	LAPILLI_CHECK_EQ(refused("enable", Json{{"id", site_a}}), std::string("400 Unknown workload management action"));
	LAPILLI_CHECK_EQ(refused("register", Json{{"id", "x"}}), std::string("400 Invalid workload registration"));
	LAPILLI_CHECK_EQ(refused("revoke_principal", Json{{"id", "x"}}), std::string("400 Invalid revocation request"));
	LAPILLI_CHECK_EQ(refused("revoke_key", Json{{"id", site_a}}), std::string("400 Invalid revocation request"));
	LAPILLI_CHECK_EQ(refused("revoke_key", Json{{"id", p.grant}, {"x", 1}}), std::string("400 Invalid revocation request"));
	// 同じ名前の登録・知らない相手への許可・同じ許可は DB が断る。文言には中身を出さない。
	LAPILLI_CHECK_EQ(refused("grant", Json{{"subject", site_a}, {"audience", "no/body"}, {"action", "hq-config"}, {"resource", "service:concordia"}}),
	                 std::string("503 Workload management unavailable"));
	LAPILLI_CHECK_EQ(refused("grant", Json{{"subject", site_a}, {"audience", site_b}, {"action", "vault"}, {"resource", "service:concordia"}, {"keys", {"A"}}}),
	                 std::string("503 Workload management unavailable"));
	LAPILLI_CHECK((command("revoke_key", Json{{"id", "10000000-0000-4000-8000-000000000001"}}) == Json{{"revoked", true}}));
}

LAPILLI_TEST("token を発行し、受け取った側が確かめる") {
	Pair p;
	const auto issued = post("/api/workload/token", p.issue);
	LAPILLI_CHECK_EQ(issued.status, 200);
	LAPILLI_CHECK_EQ(issued.cache_control, std::string("no-store"));
	const auto token = issued.body.at("access_token").get<std::string>();
	LAPILLI_CHECK(token.starts_with("wk1.") && token.size() == 47 && issued.body.size() == 1);
	const auto stored = world().db.query("SELECT token_hash, extract(epoch FROM expires_at - issued_at)::int::text, id::text FROM workload_tokens");
	LAPILLI_CHECK(stored.size() == 1 && stored.rows[0][0] == app::hash_refresh_token(token) && stored.rows[0][1] == "60");

	const auto checked = p.introspect(token);
	LAPILLI_CHECK(checked.status == 200 && checked.cache_control == "no-store" && checked.body.at("active") == true);
	const auto& claims = checked.body.at("claims");
	LAPILLI_CHECK(claims.at("kind") == "workload" && claims.at("sub") == site_a && claims.at("aud") == site_b && claims.at("jti") == *stored.rows[0][2]);
	LAPILLI_CHECK((claims.at("grants") == Json::array({Json{{"action", "vault"}, {"resource", "service:concordia"}, {"keys", {"KEY_A", "KEY_B"}}}})));
	LAPILLI_CHECK(claims.at("cnf").at("public_key").get<std::string>().starts_with("-----BEGIN PUBLIC KEY-----\n"));
	LAPILLI_CHECK_EQ(core::parse_iso8601(claims.at("exp").get<std::string>()).value() - core::parse_iso8601(claims.at("iat").get<std::string>()).value(), std::int64_t{60'000});

	// 確かめられるのは受け取った側だけ。ほかの種類の token は無効。
	auto wrong = p.check;
	wrong["client_id"] = p.a.at("client_id");
	wrong["client_secret"] = p.a.at("client_secret");
	LAPILLI_CHECK_EQ(post("/api/workload/introspect", wrong).status, 401);
	for (const auto& other : std::vector<std::string>{std::string("v4.public.abc"), "wk1." + std::string(43, 'a'), "wk1." + std::string(42, 'a') + "!", std::string("wk1"), world().token_for(alice)}) {
		const auto r = p.introspect(other);
		LAPILLI_CHECK((r.status == 200 && r.body == Json{{"active", false}}));
	}
	// 期限が過ぎた token。
	world().db.query("UPDATE workload_tokens SET issued_at = now() - interval '61 seconds', expires_at = now() - interval '1 second'");
	LAPILLI_CHECK((p.introspect(token).body == Json{{"active", false}}));
}

LAPILLI_TEST("失効はすぐに効く") {
	for (const std::string what : {"revoke_token", "revoke_grant", "revoke_key", "revoke_principal"}) {
		Pair p;
		const auto token = p.token();
		LAPILLI_CHECK(p.introspect(token).body.at("active") == true);
		const std::string id = what == "revoke_token"  ? *world().db.query("SELECT id::text FROM workload_tokens").rows[0][0]
		                       : what == "revoke_grant" ? p.grant
		                       : what == "revoke_key"   ? p.a.at("key_id").get<std::string>()
		                                                : site_a;
		LAPILLI_CHECK((command(what, Json{{"id", id}}) == Json{{"revoked", true}}));
		LAPILLI_CHECK((p.introspect(token).body == Json{{"active", false}}));
		const auto again = post("/api/workload/token", p.issue);
		LAPILLI_CHECK_EQ(again.status, what == "revoke_token" ? 200 : what == "revoke_principal" ? 401 : 403);
		LAPILLI_CHECK_EQ(world().db.query("SELECT 1 FROM workload_tokens").size(), std::size_t{what == "revoke_token" ? 2U : 1U});
	}
	// 受け取る側の失効は、鍵なら無効・本体なら 401。
	Pair p;
	const auto token = p.token();
	command("revoke_key", Json{{"id", p.b.at("key_id")}});
	LAPILLI_CHECK((p.introspect(token).body == Json{{"active", false}}));
	command("revoke_principal", Json{{"id", site_b}});
	LAPILLI_CHECK_EQ(p.introspect(token).status, 401);
	// 失効した許可の後には、同じ許可を付け直せる。
	Pair q;
	command("revoke_grant", Json{{"id", q.grant}});
	command("grant", Json{{"subject", site_a}, {"audience", site_b}, {"action", "vault"}, {"resource", "service:concordia"}, {"keys", {"KEY_C"}}});
	LAPILLI_CHECK((q.introspect(q.token()).body.at("claims").at("grants").at(0).at("keys") == Json{"KEY_C"}));
}

LAPILLI_TEST("資格と許可が揃わなければ発行しない") {
	const Pair p;
	const auto with = [&p](const char* key, const Json& value) {
		auto body = p.issue;
		body[key] = value;
		return post("/api/workload/token", body);
	};
	for (const auto& r : {with("client_id", "10000000-0000-4000-8000-000000000099"), with("client_secret", std::string(43, 'x'))}) {
		LAPILLI_CHECK((r.status == 401 && r.body == Json{{"error", "Invalid workload credentials"}}));
	}
	for (const auto& r : {with("resource", "service:other"), with("action", "monitor"), with("audience", site_a)}) {
		LAPILLI_CHECK((r.status == 403 && r.body == Json{{"error", "Workload grant unavailable"}}));
	}
	LAPILLI_CHECK(world().db.query("SELECT 1 FROM workload_tokens").empty());
	const auto samples = cr::test::sample_data("workload_samples.json");
	for (const auto& s : samples.at("requests")) {
		const auto r = post("/api/workload/" + s.at("kind").get<std::string>(), s.at("payload"));
		LAPILLI_CHECK_EQ(r.status, s.at("ok") == true ? 401 : 400); // 形が正しければ資格で断る
		if (r.status == 400) LAPILLI_CHECK((r.body == Json{{"error", "Invalid workload request"}}));
	}
}

LAPILLI_TEST("ふつうの待受では受けず、TLS の待受には workload の経路だけを載せる") {
	Pair p;
	for (const std::string path : {"/api/workload/token", "/api/workload/introspect"}) {
		const auto plain = request(http::verb::post, path, {{"Content-Type", "application/json"}, {"X-Forwarded-Proto", "https"}}, lapilli::json::stringify(p.issue));
		LAPILLI_CHECK_EQ(plain.status, 403);
		LAPILLI_CHECK_EQ(plain.error(), std::string("Workload endpoints require TLS"));
	}
	LAPILLI_CHECK(world().db.query("SELECT 1 FROM workload_tokens").empty());
	TlsClient client; // 1 つの接続で続けて送る
	const auto body = lapilli::json::stringify(p.issue);
	LAPILLI_CHECK_EQ(client.send("/health", "", "application/json", http::verb::get).status, 404);
	LAPILLI_CHECK_EQ(client.send("/api/auth/login", "{}").status, 404);
	LAPILLI_CHECK_EQ(client.send("/api/workload/token", "", "application/json", http::verb::get).status, 404);
	LAPILLI_CHECK((client.send("/api/workload/token", body, "text/plain").body == Json{{"error", "JSON is required"}}));
	LAPILLI_CHECK((client.send("/api/workload/token", "{").body == Json{{"error", "Invalid workload request"}}));
	LAPILLI_CHECK_EQ(client.send("/api/workload/token", body, "Application/JSON; charset=utf-8").status, 200);
	const auto large = client.send("/api/workload/token", std::string(16'385, ' '));
	LAPILLI_CHECK((large.status == 400 && large.body == Json{{"error", "Request body too large"}}));
	LAPILLI_CHECK_EQ(TlsClient().send("/api/workload/token", body + std::string(16'384 - body.size(), ' ')).status, 200);
	LAPILLI_CHECK_EQ(TlsClient(TLS1_2_VERSION).send("/api/workload/token", body).status, 200);
	bool old = true;
	try {
		TlsClient refused(TLS1_1_VERSION);
	} catch (const boost::system::system_error&) {
		old = false;
	}
	LAPILLI_CHECK(!old);
}

LAPILLI_TEST("発行は送り元ごとに 1 分 120 回まで") {
	const Pair p;
	TlsClient client;
	int limited = 0;
	for (int i = 0; i < 121; ++i) limited += client.send("/api/workload/token", "{}").status == 429 ? 1 : 0;
	LAPILLI_CHECK_EQ(limited, 1);
	LAPILLI_CHECK_EQ(client.send("/api/workload/introspect", "{}").status, 400);
	LAPILLI_CHECK_EQ(client.send("/api/workload/token", "{}", "application/json", http::verb::post, {{"CF-Connecting-IP", "203.0.113.9"}}).status, 400);
}

LAPILLI_TEST("Postgres が使えない間は 503 で断り、中身を出さない") {
	Pair p;
	world().db.exec_script("ALTER TABLE workload_tokens RENAME TO workload_tokens_away");
	const auto r = post("/api/workload/token", p.issue);
	world().db.exec_script("ALTER TABLE workload_tokens_away RENAME TO workload_tokens");
	LAPILLI_CHECK((r.status == 503 && r.body == Json{{"error", "Workload authority unavailable"}}));
	LAPILLI_CHECK_EQ(post("/api/workload/token", p.issue).status, 200);
}

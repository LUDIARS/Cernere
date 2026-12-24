// 外部の本人確認の、DB と Redis に触れない部分。正解は Node 版の値 (tests/external_samples.mjs)。

#include <atomic>
#include <thread>

#include "app/edge_login.hpp"
#include "app/enterprise_session.hpp"
#include "app/google_oidc.hpp"
#include "core/rs256.hpp"
#include "external_fixture.hpp"
#include "lapilli/test/check.hpp"
#include "fetch_mock.hpp"

using namespace cr;
using test::Json;

namespace {

const std::string google_certs = "https://www.googleapis.com/oauth2/v3/certs";

std::string edge_certs() { return "https://" + test::external_data().at("team").get<std::string>() + "/cdn-cgi/access/certs"; }

app::OutboundResponse respond(const Json& sample) {
	app::OutboundResponse out;
	out.status = sample.at("ok").get<bool>() ? 200 : 500;
	const auto& body = sample.at("body");
	out.body = body.is_string() ? body.get<std::string>() : lapilli::json::stringify(body);
	for (const auto& [name, value] : sample.at("headers").items()) out.headers.emplace_back(name, value.get<std::string>());
	return out;
}

/** Node 版の結果 ({value} か {status, error}) と同じ形にする。Rejected は status を持たない。 */
template <class Fn>
Json outcome(Fn&& run) {
	try {
		return Json{{"value", run()}};
	} catch (const app::AppError& e) {
		return Json{{"status", e.status()}, {"error", e.what()}};
	} catch (const app::edge::Rejected& e) {
		return Json{{"status", nullptr}, {"error", e.what()}};
	}
}

Json expected(const Json& sample) {
	if (sample.contains("value")) return Json{{"value", sample.at("value")}};
	return Json{{"status", sample.at("status")}, {"error", sample.at("error")}};
}

Json maybe(const std::optional<std::string>& value) { return value ? Json(*value) : Json(nullptr); }

std::vector<std::string> strings(const Json& list) { return list.get<std::vector<std::string>>(); }

/** 鍵の取得の手順を、同じ時刻と応答で再生する。get(kid, 時刻, 手順) は見つかったか。 */
template <class Get>
void replay(const Json& steps, const std::string& url, test::FakeNetwork& network, Get&& get) {
	const auto start = test::external_data().at("now").get<std::int64_t>();
	for (const auto& step : steps) {
		network.on(url, [&step](const app::OutboundRequest&) {
			if (step.at("response").is_null()) throw std::runtime_error("network");
			return respond(step.at("response"));
		});
		const Json got = outcome([&] { return get(step.at("kid").get<std::string>(), start + step.at("at").get<std::int64_t>(), step); });
		LAPILLI_CHECK_EQ(lapilli::json::stringify(got), lapilli::json::stringify(expected(step)));
		LAPILLI_CHECK_EQ(network.count(url), step.at("fetches").get<std::size_t>());
	}
}

} // namespace

LAPILLI_TEST("Google の ID token は、メール以外は Node 版と同じものだけを通す") {
	const auto& data = test::external_data();
	// Node 版は確認済みのメールが無い token を断る。C++ 版はメールを見ない (PORTING.md §4)。
	const std::set<std::string> about_mail{"未確認のメール", "確認済みが文字列", "メールなし", "メールの形", "メールの空白", "メールの長さ"};
	const Json accepted = expected(data.at("google").at(0));
	std::size_t ignored = 0;
	for (const auto& sample : data.at("google")) {
		test::FakeNetwork network;
		network.on(google_certs, 200, Json{{"keys", Json::array({data.at("googleJwk")})}});
		app::External external(network.outbound());
		const app::google::Expected want{sample.at("clientId").get<std::string>(), sample.at("nonce").get<std::string>(), strings(sample.at("hostedDomains"))};
		const Json got = outcome([&] {
			const auto id = app::google::verify_id_token(external, sample.at("token").get<std::string>(), want, data.at("now").get<std::int64_t>());
			return Json{{"sub", id.sub}, {"name", maybe(id.name)}, {"picture", maybe(id.picture)}};
		});
		const auto name = sample.at("name").get<std::string>() + " ";
		const bool mail_case = about_mail.contains(sample.at("name").get<std::string>());
		ignored += mail_case;
		Json want_result = mail_case ? accepted : expected(sample);
		if (want_result.contains("value")) want_result.at("value").erase("email");
		LAPILLI_CHECK_EQ(name + lapilli::json::stringify(got), name + lapilli::json::stringify(want_result));
	}
	LAPILLI_CHECK_EQ(ignored, about_mail.size());
}

LAPILLI_TEST("Google の鍵は期限の内だけ使い、取り直しは 1 分に 1 回") {
	for (const auto& steps : test::external_data().at("googleKeys")) {
		test::FakeNetwork network;
		const auto fetch = network.outbound();
		app::GoogleSigningKeys keys;
		replay(steps, google_certs, network, [&](const std::string& kid, std::int64_t now, const Json&) {
			keys.get(fetch, kid, now);
			return true;
		});
	}
}

LAPILLI_TEST("Cloudflare Access の鍵は、取れない間は手元の鍵で続ける") {
	const auto team = test::external_data().at("team").get<std::string>();
	for (const auto& steps : test::external_data().at("edgeKeys")) {
		test::FakeNetwork network;
		const auto fetch = network.outbound();
		app::EdgeSigningKeys keys;
		replay(steps, edge_certs(), network, [&](const std::string& kid, std::int64_t now, const Json& step) {
			return keys.get(fetch, team, kid, now, step.at("extra") != false).has_value();
		});
	}
}

LAPILLI_TEST("鍵の取得は同時に 1 本だけで、待っていた側もその結果を使う") {
	const auto& data = test::external_data();
	const auto now = data.at("now").get<std::int64_t>();
	const auto team = data.at("team").get<std::string>();
	for (const bool ok : {true, false}) {
		test::FakeNetwork network;
		const auto slow = [ok](const Json& jwk) {
			return [ok, body = lapilli::json::stringify(Json{{"keys", Json::array({jwk})}})](const app::OutboundRequest&) {
				std::this_thread::sleep_for(std::chrono::milliseconds(200));
				return app::OutboundResponse{ok ? 200 : 503, {}, body};
			};
		};
		network.on(google_certs, slow(data.at("googleJwk")));
		network.on(edge_certs(), slow(data.at("edgeJwk")));
		app::External external(network.outbound());
		std::atomic<int> google = 0, edge = 0;
		{
			std::vector<std::jthread> threads;
			for (int i = 0; i < 6; ++i) {
				threads.emplace_back([&] {
					try {
						external.google_keys.get(external.fetch, "kid-1", now);
						++google;
					} catch (const app::AppError& e) {
						if (e.status() != 503) google += 100;
					}
				});
				threads.emplace_back([&] { edge += external.edge_keys.get(external.fetch, team, "kid-1", now).has_value(); });
			}
		}
		LAPILLI_CHECK_EQ(google.load(), ok ? 6 : 0);
		LAPILLI_CHECK_EQ(edge.load(), ok ? 6 : 0);
		LAPILLI_CHECK_EQ(network.count(google_certs), std::size_t{1});
		// 一度も取れていない team は、次に来た要求がまた取りに行く。待っていた分は増やさない。
		LAPILLI_CHECK(network.count(edge_certs()) == 1 || !ok);
	}
}

LAPILLI_TEST("Cloudflare Access の assertion の拒否の理由は Node 版と同じ") {
	const auto& data = test::external_data();
	for (const auto& sample : data.at("edgeAssertions")) {
		test::FakeNetwork network;
		network.on(edge_certs(), 200, Json{{"keys", Json::array({data.at("edgeJwk")})}});
		app::External external(network.outbound());
		const auto& b = sample.at("binding");
		app::edge::Binding binding;
		binding.team_domain = b.at("teamDomain").get<std::string>();
		binding.aud_tags = strings(b.at("audTags"));
		binding.allowed_email_domains = strings(b.at("allowedEmailDomains"));
		if (!b.at("subjectClaim").is_null()) binding.subject_claim = b.at("subjectClaim").get<std::string>();
		const Json got = outcome([&] {
			const auto c = app::edge::verify_assertion(external, binding, sample.at("token").get<std::string>(), data.at("now").get<std::int64_t>());
			return Json{{"email", c.email}, {"cfSub", c.cf_sub}, {"idpSubject", maybe(c.idp_subject)}, {"identityNonce", maybe(c.identity_nonce)},
			            {"customName", maybe(c.custom_name)}};
		});
		const auto name = sample.at("name").get<std::string>() + " ";
		LAPILLI_CHECK_EQ(name + lapilli::json::stringify(got), name + lapilli::json::stringify(expected(sample)));
	}
}

LAPILLI_TEST("大きすぎる・形の違う token は鍵を取りに行く前に断る") {
	test::FakeNetwork network;
	app::External external(network.outbound());
	const app::google::Expected want{"client", "nonce", {}};
	for (const auto& token : {std::string(), std::string("a.b.c"), std::string(20'000, 'a') + ".e30.x"}) {
		LAPILLI_CHECK_EQ(lapilli::json::stringify(outcome([&] {
			                 app::google::verify_id_token(external, token, want, 0);
			                 return Json(true);
		                 })),
		                 std::string(R"({"status":401,"error":"Invalid Google ID token"})"));
	}
	LAPILLI_CHECK(network.sent().empty());
}

LAPILLI_TEST("外への通信は https だけで、時間と大きさの上限を付け、転送に従わない") {
	std::optional<portus::FetchRequest> seen;
	test::mock_fetch = [&](const std::string& url, const portus::FetchRequest& request) {
		LAPILLI_CHECK_EQ(url, std::string("https://a.example/x"));
		seen = request;
		portus::FetchResponse response;
		response.status = 201;
		response.headers.add("cache-control", "max-age=1");
		response.body = R"({"ok":true})";
		return response;
	};
	const auto fetch = app::make_outbound();
	app::OutboundRequest request;
	request.method = "POST";
	request.url = "https://a.example/x";
	request.headers = {{"X-A", "1"}};
	request.body = "b";
	const auto response = fetch(request);
	LAPILLI_CHECK(response.ok() && response.json()->at("ok") == true);
	LAPILLI_CHECK_EQ(response.header("Cache-Control"), std::string("max-age=1"));
	LAPILLI_CHECK(seen && seen->method == "POST" && seen->body == "b" && seen->headers == portus::HeaderList({{"User-Agent", "Cernere"}, {"X-A", "1"}}));
	LAPILLI_CHECK(seen->timeout_ms == 10'000 && seen->max_response_bytes == 1024 * 1024 && !seen->return_redirects && seen->ca_file.empty());
	seen.reset();
	request.url = "http://a.example/x";
	bool refused = false;
	try {
		fetch(request);
	} catch (const std::invalid_argument&) {
		refused = true;
	}
	LAPILLI_CHECK(refused && !seen);
	test::mock_fetch = nullptr;
}

LAPILLI_TEST("企業認証の assertion は Node 版と同じものだけを通す") {
	const auto& data = test::external_data();
	for (const auto& sample : data.at("enterprise")) {
		test::FakeNetwork network;
		network.on(edge_certs(), 200, Json{{"keys", Json::array({data.at("edgeJwk")})}});
		app::External external(network.outbound());
		const auto& c = sample.at("connection");
		app::enterprise::Connection connection;
		connection.team_domain = c.at("teamDomain").get<std::string>();
		connection.audience = c.at("audience").get<std::string>();
		connection.revision = c.at("revision").get<std::string>();
		connection.require_mfa = c.at("requireMfa").get<bool>();
		connection.max_authentication_age = c.at("maxAuthenticationAge").get<std::int64_t>();
		const Json got = outcome([&] {
			const auto a = app::enterprise::verify_cloudflare(external, connection, sample.at("token").get<std::string>(), data.at("now").get<std::int64_t>());
			return Json{{"subject", a.subject}, {"userId", a.user_id}, {"authTime", a.auth_time}, {"amr", a.amr}, {"expiresAt", a.expires_at},
			            {"issuedAt", a.issued_at}, {"authenticationRevision", a.revision}};
		});
		const auto name = sample.at("name").get<std::string>() + " ";
		LAPILLI_CHECK_EQ(name + lapilli::json::stringify(got), name + lapilli::json::stringify(expected(sample)));
	}
}

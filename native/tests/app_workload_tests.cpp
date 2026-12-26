// Domain: workload-authority
// workload の権限の、DB に触れない部分。正解は Node 版の値 (tests/workload_samples.mjs)。

#include "app/config.hpp"
#include "app/user_session.hpp"
#include "app/workload.hpp"
#include "core/env.hpp"
#include "core/time.hpp"
#include "lapilli/json.hpp"
#include "lapilli/test/check.hpp"
#include "sample_data.hpp"

using namespace cr;
using Json = lapilli::json::Json;

namespace {

const Json& data() {
	static const Json parsed = cr::test::sample_data("workload_samples.json");
	return parsed;
}
std::string dump(const Json& value) { return lapilli::json::stringify(value); }

/** Node 版の結果と同じ値・同じ失敗か。 */
void same(const Json& sample, const std::function<Json()>& run) {
	try {
		const auto value = run();
		LAPILLI_CHECK(sample.contains("value"));
		if (sample.contains("value")) LAPILLI_CHECK_EQ(dump(value), dump(sample.at("value")));
	} catch (const app::AppError& e) {
		LAPILLI_CHECK_EQ(std::to_string(e.status()) + " " + e.what(),
		                 sample.contains("error") ? dump(sample.at("status")) + " " + sample.at("error").get<std::string>() : "ok " + dump(sample));
	}
}

app::workload::Snapshot snapshot(const Json& s) {
	const auto text = [](const Json& row, const char* key) { return row.at(key).get<std::string>(); };
	const auto revoked = [](const Json& row) { return !row.at("revokedAt").is_null(); };
	const auto time = [](const Json& value) { return core::parse_iso8601(value.get<std::string>()).value(); };
	const auto principal = [&](const Json& r) { return app::workload::Principal{text(r, "id"), text(r, "clientId"), {}, revoked(r)}; };
	const auto key = [&](const Json& r) { return app::workload::Key{text(r, "id"), text(r, "subject"), text(r, "publicKeyPem"), revoked(r)}; };
	const auto &g = s.at("grant"), &t = s.at("token");
	return {principal(s.at("subject")),
	        principal(s.at("target")),
	        key(s.at("key")),
	        key(s.at("targetKey")),
	        {text(g, "id"), text(g, "subject"), text(g, "audience"), text(g, "action"), text(g, "resource"), g.at("keys"), revoked(g)},
	        {text(t, "id"), text(t, "subject"), text(t, "audience"), text(t, "keyId"), text(t, "grantId"), time(t.at("issuedAt")), time(t.at("expiresAt")), revoked(t)}};
}

} // namespace

LAPILLI_TEST("登録と許可の入力は Node 版と同じものだけを通す") {
	for (const auto& s : data().at("registrations")) same(s, [&] { return app::workload::parse_registration(s.at("payload")); });
	for (const auto& s : data().at("grants")) same(s, [&] { return app::workload::parse_grant(s.at("payload")); });
}

LAPILLI_TEST("token の中身は、失効・食い違い・期限のどれか 1 つで無くなる") {
	int valid = 0;
	for (const auto& s : data().at("claims")) {
		const auto found = app::workload::claims(snapshot(s.at("state")), s.at("now").get<std::int64_t>());
		LAPILLI_CHECK_EQ(dump(found), dump(s.at("value")));
		if (!found.is_null()) ++valid;
	}
	LAPILLI_CHECK_EQ(valid, 3); // 正常・期限の 1 ms 前・vault 以外
}

LAPILLI_TEST("TLS の待受の設定は 3 つ揃ったときだけ有効") {
	for (const auto& s : data().at("listeners")) {
		const auto env = [&s](const std::string& name) -> std::optional<std::string> {
			return s.at("env").contains(name) ? std::optional(s.at("env").at(name).get<std::string>()) : std::nullopt;
		};
		std::string error;
		std::optional<app::WorkloadTls> found;
		try {
			found = app::read_workload_tls(env, 8080);
		} catch (const core::ConfigError& e) {
			error = e.what();
		}
		LAPILLI_CHECK_EQ(error, s.contains("error") ? s.at("error").get<std::string>() : std::string());
		if (s.contains("error")) continue;
		const auto& expected = s.at("value");
		LAPILLI_CHECK_EQ(found.has_value(), !expected.is_null());
		if (!found) continue;
		LAPILLI_CHECK((Json{{"tls", Json{{"cert_file_name", found->cert_file}, {"key_file_name", found->key_file}}}, {"port", found->port}} == expected));
	}
}

LAPILLI_TEST("サービス間の接続の設定: 鍵が無ければ開かず、port だけ・不正・重なりは起動しない") {
	const auto read = [](std::map<std::string, std::string> values) {
		const core::EnvSource env = [values = std::move(values)](std::string_view key) -> std::optional<std::string> {
			const auto found = values.find(std::string(key));
			return found == values.end() ? std::nullopt : std::optional(found->second);
		};
		try {
			const auto link = app::read_service_link(env, 8080, app::WorkloadTls{"cert", "key", 8443});
			return link ? link->private_key_pem + "|" + std::to_string(link->port.value_or(0)) + (link->host.empty() ? "" : "|" + link->host) : std::string("closed");
		} catch (const core::ConfigError& e) {
			return std::string(e.what());
		}
	};
	const std::string key = "CERNERE_SERVICE_LINK_KEY", port = "CERNERE_SERVICE_LINK_PORT", host = "CERNERE_SERVICE_LINK_HOST";
	LAPILLI_CHECK_EQ(read({}), std::string("closed"));
	LAPILLI_CHECK_EQ(read({{key, " "}, {port, ""}}), std::string("closed"));
	LAPILLI_CHECK_EQ(read({{key, "a\\nb\\n"}}), std::string("a\nb|0"));
	LAPILLI_CHECK_EQ(read({{key, "a"}, {port, "9000"}}), std::string("a|9000"));
	LAPILLI_CHECK_EQ(read({{port, "9000"}}), std::string("CERNERE_SERVICE_LINK_PORT requires CERNERE_SERVICE_LINK_KEY"));
	LAPILLI_CHECK_EQ(read({{key, "a"}, {port, "70000"}}), std::string("CERNERE_SERVICE_LINK_PORT must be an integer port between 1 and 65535"));
	for (const std::string taken : {"8080", "8443"}) {
		LAPILLI_CHECK_EQ(read({{key, "a"}, {port, taken}}), std::string("CERNERE_SERVICE_LINK_PORT must differ from the other listeners"));
	}
	LAPILLI_CHECK_EQ(read({{key, "a"}, {host, "127.0.0.1"}}), std::string("CERNERE_SERVICE_LINK_HOST requires CERNERE_SERVICE_LINK_PORT"));
	for (const std::string inside : {"127.0.0.1", "10.1.2.3", "172.16.0.1", "172.31.255.254", "192.168.0.9", "100.64.0.1", "100.127.255.254", "::1", "fd7a:115c:a1e0::1"}) {
		LAPILLI_CHECK_EQ(read({{key, "a"}, {port, "9000"}, {host, " " + inside + " "}}), "a|9000|" + inside);
	}
	for (const std::string outside : {"0.0.0.0", "::", "203.0.113.5", "172.32.0.1", "100.63.0.1", "100.128.0.1", "192.169.0.1", "2001:db8::1", "::ffff:10.0.0.1", "localhost", "10.0.0.1,10.0.0.2", "10.0.0"}) {
		LAPILLI_CHECK_EQ(read({{key, "a"}, {port, "9000"}, {host, outside}}), std::string("CERNERE_SERVICE_LINK_HOST must be one loopback, private or tailnet IP address"));
	}
}

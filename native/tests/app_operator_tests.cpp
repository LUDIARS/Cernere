// Domain: platform-ops
// 運用の道具の、DB に触れない部分。server/tests/scripts/・server/tests/project/vault-*.test.ts の振る舞いを移した。

#include <concepts>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>

#include "app/operator_tools.hpp"
#include "app/user_session.hpp"
#include "lapilli/fs.hpp"
#include "io/pg.hpp"
#include "lapilli/test/check.hpp"
#include "steps_fixture.hpp"

using namespace cr;
using app::Json;
namespace op = app::operators;

namespace {

using Values = std::map<std::string, std::string>;

core::EnvSource env_of(Values values) {
	return [values = std::move(values)](const std::string& name) -> std::optional<std::string> {
		const auto it = values.find(name);
		return it == values.end() ? std::nullopt : std::optional(it->second);
	};
}
template <std::invocable Fn>
std::string failure(Fn&& run) {
	try {
		run();
	} catch (const std::exception& e) {
		return op::failure_message(e);
	}
	return "ok";
}

/** 送った要求を残し、決めた順に答える管理の口。 */
struct Vault {
	std::vector<app::OutboundRequest> sent;
	std::vector<app::OutboundResponse> replies;
	app::Outbound outbound() {
		return [this](const app::OutboundRequest& r) {
			sent.push_back(r);
			if (sent.size() > replies.size()) return app::OutboundResponse{200, {}, R"({"ok":true})"};
			const auto& reply = replies[sent.size() - 1];
			if (reply.status == 0) throw std::runtime_error("private-secret");
			return reply;
		};
	}
};
app::OutboundResponse answer(const Json& body, int status = 200) { return {status, {}, lapilli::json::stringify(body)}; }

const Values agent{{"EXCUBITOR_URL", "http://127.0.0.1:23456"}, {"EXCUBITOR_AGENT_TOKEN", " fixture-token "}};
const std::vector<std::string> both{"DATABASE_URL", "REDIS_URL"};
const app::ProjectCredentials credentials{"aedilis", "dummy-client-id", "dummy-client-secret"};
const std::string saved_nothing = "Vault credential save failed; Cernere DB was not updated";
const std::string id_name = "EXCUBITOR_CERNERE_CLIENT_ID", secret_name = "EXCUBITOR_CERNERE_CLIENT_SECRET";

Json status() {
	return Json{{"bindings", Json{{"excubitor", Json::array({Json{{"name", "SHARED_OLD"}, {"present", true}}})}}},
	            {"projects", Json::array({Json{{"id", "project/one"}, {"bindings", Json{{"excubitor", Json::array({Json{{"name", "PROJECT_OLD"}, {"present", false}}})}}}}})}};
}

} // namespace

LAPILLI_TEST("管理の口は、明示した同じ PC の http だけを使う") {
	LAPILLI_CHECK_EQ(op::vault_endpoint(env_of({{"EXCUBITOR_URL", " http://localhost:23456/ "}, {"EXCUBITOR_PORT", "23457"}})), std::string("http://localhost:23456"));
	LAPILLI_CHECK_EQ(op::vault_endpoint(env_of({{"EXCUBITOR_PORT", "23457"}})), std::string("http://127.0.0.1:23457"));
	const std::string refused = "Set EXCUBITOR_URL or EXCUBITOR_PORT to the loopback Excubitor management endpoint";
	for (const std::string url : {"https://remote.example", "https://127.0.0.1:1", "http://10.0.0.1:23456", "http://127.0.0.1:23456/path", "http://127.0.0.1:23456/?a", "http://user:secret@localhost:23456",
	                              "http://localhost:0", "invalid-secret"}) {
		LAPILLI_CHECK_EQ(failure([&] { op::vault_endpoint(env_of({{"EXCUBITOR_URL", url}, {"EXCUBITOR_PORT", "1"}})); }), refused);
	}
	for (const std::string port : {"", "0", "x", "70000", "1 "}) LAPILLI_CHECK_EQ(failure([&] { op::vault_endpoint(env_of({{"EXCUBITOR_PORT", port}})); }), refused);
}

LAPILLI_TEST("足りない設定だけを secret agent から受け取る") {
	Vault none;
	const auto ready = op::with_injected(env_of({{"DATABASE_URL", "d"}, {"REDIS_URL", "r"}}), both, none.outbound());
	LAPILLI_CHECK(none.sent.empty() && ready("DATABASE_URL") == "d");

	Vault vault;
	vault.replies = {answer(Json{{"source", "vault"}, {"secrets", Json{{"DATABASE_URL", "new"}, {"REDIS_URL", "redis"}, {"JWT_SECRET", "j"}}}})};
	auto values = agent;
	values["DATABASE_URL"] = "existing";
	const auto filled = op::with_injected(env_of(values), both, vault.outbound());
	LAPILLI_CHECK(filled("DATABASE_URL") == "existing" && filled("REDIS_URL") == "redis" && filled("JWT_SECRET") == "j" && !filled("OTHER"));
	LAPILLI_CHECK_EQ(vault.sent.size(), std::size_t{1});
	const auto& r = vault.sent[0];
	LAPILLI_CHECK(r.method == "POST" && r.url == "http://127.0.0.1:23456/api/v1/secrets/resolve" && r.body == R"({"service":"cernere"})" && r.timeout_ms == 10'000);
	LAPILLI_CHECK(r.headers.at(1).second == "Bearer fixture-token");
}

LAPILLI_TEST("secret agent の失敗は種類だけを出す") {
	const auto with = [](app::OutboundResponse reply, Values values = agent) {
		Vault vault;
		vault.replies = {std::move(reply)};
		return failure([&] { op::with_injected(env_of(values), both, vault.outbound()); });
	};
	const std::string keys = " [DATABASE_URL, REDIS_URL]";
	for (const auto& [code, name] : {std::pair{401, "unauthorized"}, {403, "keys_not_bound"}, {404, "no_mapping"}, {502, "fetch_failed"}, {500, "http_error"}}) {
		LAPILLI_CHECK_EQ(with({code, {}, "response-secret"}), std::string("script-env: ") + name + keys);
	}
	LAPILLI_CHECK_EQ(with({0, {}, ""}), "script-env: unreachable" + keys);
	for (const std::string body : {"malformed-secret", "null", "[]", R"({"source":"infisical","secrets":{}})", R"({"source":"vault"})", R"({"source":"vault","secrets":[]})",
	                               R"({"source":"vault","secrets":{"DATABASE_URL":123}})", R"({"source":"vault","secrets":{"BAD=KEY":"x"}})", R"({"source":"vault","secrets":{"EXTRA":"nul\u0000value"}})"}) {
		LAPILLI_CHECK(with({200, {}, body}).starts_with("script-env: invalid_response"));
	}
	LAPILLI_CHECK_EQ(with(answer(Json{{"source", "vault"}, {"secrets", Json{{"DATABASE_URL", "d"}}}})), std::string("script-env: missing_env [REDIS_URL]"));
	auto blank = agent;
	blank["DATABASE_URL"] = " ";
	LAPILLI_CHECK_EQ(with(answer(Json{{"source", "vault"}, {"secrets", Json{{"DATABASE_URL", "d"}, {"REDIS_URL", "r"}}}}), blank), std::string("script-env: missing_env [DATABASE_URL]"));
	LAPILLI_CHECK_EQ(with(answer(Json()), {}), std::string("script-env: no_endpoint"));
}

LAPILLI_TEST("secret agent の token は、環境変数・指定したファイル・決まった場所の順") {
	auto name = lapilli::fs::to_utf8(std::filesystem::temp_directory_path() / "cernere-代理-XXXXXX");
	LAPILLI_CHECK(::mkdtemp(name.data()) != nullptr);
	const auto home = lapilli::fs::from_utf8(name);
	const auto standard = home / ".config" / "Excubitor" / "secret-agent.token";
	std::filesystem::create_directories(standard.parent_path());
	std::ofstream(standard) << " home-token\n";
	std::ofstream(home / "explicit") << "file-token\n";
	std::ofstream(home / "empty") << " \n";
	const auto token = [&](Values values) {
		values["EXCUBITOR_PORT"] = "1";
		values["HOME"] = lapilli::fs::to_utf8(home);
		Vault vault;
		vault.replies = {answer(Json{{"source", "vault"}, {"secrets", Json{{"DATABASE_URL", "d"}}}})};
		const auto result = failure([&] { op::with_injected(env_of(values), {"DATABASE_URL"}, vault.outbound()); });
		return result == "ok" ? vault.sent[0].headers.at(1).second : result;
	};
	LAPILLI_CHECK_EQ(token({}), std::string("Bearer home-token"));
	LAPILLI_CHECK_EQ(token({{"APPDATA", lapilli::fs::to_utf8(home / ".config")}, {"HOME", "/none"}}), std::string("Bearer home-token"));
	LAPILLI_CHECK_EQ(token({{"EXCUBITOR_AGENT_TOKEN_PATH", lapilli::fs::to_utf8(home / "explicit")}}), std::string("Bearer file-token"));
	LAPILLI_CHECK_EQ(token({{"EXCUBITOR_AGENT_TOKEN", "injected"}, {"EXCUBITOR_AGENT_TOKEN_PATH", lapilli::fs::to_utf8(home / "explicit")}}), std::string("Bearer injected"));
	// 指定したファイルが読めない・空なら、ほかの場所で代えない。
	for (const std::string file : {"empty", "missing"}) LAPILLI_CHECK_EQ(token({{"EXCUBITOR_AGENT_TOKEN_PATH", lapilli::fs::to_utf8(home / file)}}), std::string("script-env: no_token"));
	std::filesystem::remove_all(home);
}

LAPILLI_TEST("資格情報は、ほかの紐付けを残して Vault に入れる") {
	for (const auto& project : {std::optional<std::string>(), std::optional<std::string>("project/one")}) {
		Vault vault;
		vault.replies = {answer(status())};
		op::save_credentials("http://127.0.0.1:23456", credentials, {"excubitor", project, {}}, vault.outbound());
		const std::string base = "http://127.0.0.1:23456/api/v1/vault", suffix = project ? "?project=project%2Fone" : "";
		LAPILLI_CHECK_EQ(vault.sent.size(), std::size_t{4});
		LAPILLI_CHECK(vault.sent[0].method == "GET" && vault.sent[0].url == base);
		LAPILLI_CHECK(vault.sent[1].method == "PUT" && vault.sent[1].url == base + "/bindings/excubitor" + suffix);
		LAPILLI_CHECK((lapilli::json::parse(vault.sent[1].body) == Json{{"names", {project ? "PROJECT_OLD" : "SHARED_OLD", id_name, secret_name}}}));
		LAPILLI_CHECK(vault.sent[2].url == base + "/entries/" + id_name + suffix && vault.sent[2].body == R"({"value":"dummy-client-id"})");
		LAPILLI_CHECK(vault.sent[3].url == base + "/entries/" + secret_name + suffix && vault.sent[3].body == R"({"value":"dummy-client-secret"})");
	}
	Vault bound; // もう紐付いていれば、紐付けは送り直さない
	auto full = status();
	full["bindings"]["excubitor"] = Json::array({Json{{"name", id_name}, {"present", true}}, Json{{"name", secret_name}, {"present", true}}});
	bound.replies = {answer(full)};
	op::save_credentials("http://127.0.0.1:23456", credentials, {"excubitor", {}, {}}, bound.outbound());
	LAPILLI_CHECK(bound.sent.size() == 3 && bound.sent[1].url.ends_with(id_name));
}

LAPILLI_TEST("Vault の失敗はそこで止め、中身を出さない") {
	for (std::size_t failing = 0; failing < 4; ++failing) {
		for (const int code : {403, 0}) {
			Vault vault;
			vault.replies.assign(4, answer(status()));
			vault.replies[failing] = {code, {}, "dummy-client-secret"};
			LAPILLI_CHECK_EQ(failure([&] { op::save_credentials("http://127.0.0.1:1", credentials, {"excubitor", {}, {}}, vault.outbound()); }), saved_nothing);
			LAPILLI_CHECK_EQ(vault.sent.size(), failing + 1);
		}
	}
	for (const std::string body : {"{}", R"({"bindings":{},"projects":[]})", "dummy-client-secret", R"({"bindings":[],"projects":[{"id":"missing"}]})"}) {
		Vault vault;
		vault.replies = {{200, {}, body}};
		LAPILLI_CHECK_EQ(failure([&] { op::save_credentials("http://127.0.0.1:1", credentials, {"excubitor", "missing", {}}, vault.outbound()); }), saved_nothing);
		LAPILLI_CHECK_EQ(vault.sent.size(), std::size_t{1});
	}
	LAPILLI_CHECK_EQ(op::credential_names("aedilis", {}).first, id_name);
	LAPILLI_CHECK_EQ(op::credential_names("EducationLab", {}).second, std::string("EDUCATIONLAB_CERNERE_CLIENT_SECRET"));
	LAPILLI_CHECK_EQ(op::credential_names("a-b_c", {}).first, std::string("A_B_C_CERNERE_CLIENT_ID"));
	LAPILLI_CHECK_EQ(op::credential_names("aedilis", "CUSTOM").first, std::string("CUSTOM_CERNERE_CLIENT_ID"));
	LAPILLI_CHECK_EQ(failure([] { op::credential_names("aedilis", "bad/prefix"); }), std::string("Invalid Vault credential prefix"));
}

LAPILLI_TEST("引数の誤りは、どこにも繋がず使い方を出す") {
	const std::vector<std::vector<std::string>> wrong{
	    {}, {"nope"}, {"grant-admin"}, {"grant-admin", "a", "b"}, {"register-project", "--file", "x"}, {"register-project", "--service", "x"}, {"rotate-project-secret", "--project", "p", "--service"},
	    {"rotate-project-secret", "--project", "p", "--service", "s", "--unknown", "v"}, {"rotate-project-secret", "--project", "p", "--service", "s", "--vault-project", ""},
	    {"rotate-project-secret", "--project", "p", "--project", "q", "--service", "s"}, {"rotate-project-secret", "p"}, {"grant-data-sharing", "--project", "p"},
	    {"grant-data-sharing", "--project", "p", "--grant-to", "q", "--access", "write"}, {"register-oidc-client", "--name", "n"}, {"register-oidc-client", "--redirect", "r"}};
	Vault vault;
	for (const auto& arguments : wrong) LAPILLI_CHECK_EQ(failure([&] { op::run(arguments, env_of({}), vault.outbound()); }), op::usage());
	LAPILLI_CHECK_EQ(failure([&] { op::run({"grant-admin", "me"}, env_of({}), vault.outbound()); }), std::string("The user id must be a UUID"));
	LAPILLI_CHECK_EQ(failure([&] { op::run({"rotate-project-secret", "--project=p", "--service=s", "--env-prefix=bad/x"}, env_of(agent), vault.outbound()); }), std::string("Invalid Vault credential prefix"));
	LAPILLI_CHECK(failure([&] { op::run({"rotate-project-secret", "--project=p", "--service=s"}, env_of({}), vault.outbound()); }).starts_with("Set EXCUBITOR_URL"));
	LAPILLI_CHECK_EQ(failure([&] { op::run({"register-project", "--file=/no/such", "--service=s"}, env_of(agent), vault.outbound()); }), std::string("The definition file cannot be read"));
	LAPILLI_CHECK(vault.sent.empty());
	LAPILLI_CHECK_EQ(op::failure_message(std::runtime_error("postgres://user:secret@host")), std::string("Script operation failed; values are not displayed"));
}

LAPILLI_TEST("Vault に書く段を知らせ、失敗した段の名前を残す") {
	Vault vault;
	vault.replies = {answer(status())};
	test::RecordedSteps steps;
	op::save_credentials("http://127.0.0.1:1", credentials, {"excubitor", {}, {}}, vault.outbound(), steps, steps.root());
	LAPILLI_CHECK_EQ(steps.events, (std::vector<std::string>{"read-bindings begin", "read-bindings done", "write-bindings begin", "write-bindings done {\"changed\":true}", "write-id begin", "write-id done",
	                                                         "write-secret begin", "write-secret done"}));
	Vault refusing;
	refusing.replies = {answer(status()), answer(Json{{"ok", true}}), answer(Json{{"error", "private-secret"}}, 500)};
	test::RecordedSteps failed;
	LAPILLI_CHECK_EQ(failure([&] { op::save_credentials("http://127.0.0.1:1", credentials, {"excubitor", {}, {}}, refusing.outbound(), failed, failed.root()); }), saved_nothing);
	LAPILLI_CHECK_EQ(failed.last(), std::string("write-id failed vault-refused"));
	// 前の段で止められたら、秘密を書きに行かない。
	Vault untouched;
	untouched.replies = {answer(status())};
	test::RecordedSteps stopped;
	stopped.stop_at = "write-id";
	LAPILLI_CHECK_EQ(failure([&] { op::save_credentials("http://127.0.0.1:1", credentials, {"excubitor", {}, {}}, untouched.outbound(), stopped, stopped.root()); }),
	                 std::string("Script operation failed; values are not displayed"));
	LAPILLI_CHECK_EQ(untouched.sent.size(), std::size_t{2});
}

LAPILLI_TEST("段のある操作の項目を、同じ意味の引数にする") {
	const auto& commands = op::chain_commands();
	const auto& registering = commands.at(0);
	LAPILLI_CHECK_EQ(op::arguments_from(registering, Json{{"service", "s"}, {"file", "--x"}, {"envPrefix", "P"}, {"vaultProject", "v 1"}}),
	                 (std::vector<std::string>{"register-project", "--file=--x", "--service=s", "--vault-project=v 1", "--env-prefix=P"}));
	LAPILLI_CHECK_EQ(failure([&] { op::arguments_from(registering, Json{{"service", 1}}); }), std::string("Field service must be a string"));
	LAPILLI_CHECK_EQ(failure([&] { op::arguments_from(registering, Json{{"service", "s"}, {"secret", "private-secret"}}); }), std::string("An unknown field was given"));
	const auto kind = [](const std::exception& error, const std::string& step = {}) { return op::step_failure(error, step).kind; };
	LAPILLI_CHECK_EQ(kind(app::AppError(409, "x")), std::string("already-exists"));
	LAPILLI_CHECK_EQ(kind(app::AppError(404, "x")), std::string("not-found"));
	LAPILLI_CHECK_EQ(kind(app::AppError(400, "x")), std::string("definition-invalid"));
	LAPILLI_CHECK_EQ(kind(io::DbError("x", "55006")), std::string("database-busy"));
	LAPILLI_CHECK_EQ(kind(io::DbError("x", "08006")), std::string("database-failed"));
	LAPILLI_CHECK_EQ(kind(io::DbError("x", "08006"), "commit"), std::string("commit-failed"));
	LAPILLI_CHECK_EQ(kind(std::runtime_error("private-secret")), std::string("internal"));
}

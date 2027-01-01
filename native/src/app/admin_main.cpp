// Domain: platform-ops
// @implements SPEC-ADMIN-BOOTSTRAP
// cernere-admin: サーバの上の運用者が使う 1 回限りの操作 (使い方は operators::usage)。
// 結果は標準出力、失敗は標準エラーと終了コード 1。OIDC の client の秘密だけは画面に 1 回出し、ほかの秘密は出さない。
// 時間のかかる操作は、--json だけを付けて起動すると、標準入力の一行で項目を受け、段の様子を一行ずつの JSON で返す。

#include <algorithm>
#include <iostream>
#include <optional>

#include <unistd.h>

#include "app/chain_lines.hpp"
#include "app/logging.hpp"
#include "app/operator_tools.hpp"
#include "app/private_channel.hpp"
#include "app/site_data.hpp"
#include "core/log.hpp"

namespace {

using namespace cr;
namespace operators = app::operators;

/** 失敗の文を、標準エラーと記録に残す。記録の場所が使えなくても、標準エラーには出す。 */
void report_failure(const std::string& message, const core::EnvSource& env) {
	try {
		const app::FileLogs logs(env);
		core::log::error(message);
	} catch (const std::exception&) {
		std::cerr << message << std::endl;
	}
}

/** 済んだ操作を記録に残す。記録の場所が使えなくても、操作は成功のままにする。 */
void record_success(const std::string& message, const core::EnvSource& env) {
	try {
		const app::FileLogs logs(env);
		core::log::info(message);
	} catch (const std::exception&) {
		std::cerr << message << std::endl;
	}
}

/** "<コマンド> --json" なら、その操作。 */
const operators::ChainCommand* json_command(const std::vector<std::string>& arguments) {
	if (arguments.size() != 2 || arguments[1] != "--json") return nullptr;
	const auto& commands = operators::chain_commands();
	const auto found = std::find_if(commands.begin(), commands.end(), [&](const auto& command) { return command.name == arguments[0]; });
	return found == commands.end() ? nullptr : &*found;
}

int run_json(const operators::ChainCommand& command, const core::EnvSource& env) {
	core::log::keep_stdout_free();
	app::chain::LineCommand lines;
	lines.name = command.root;
	lines.timeout_ms = command.timeout_ms;
	lines.cancellable = command.cancellable;
	lines.prepare = [&command, &env](const app::Json& fields) {
		return [arguments = operators::arguments_from(command, fields), &env](core::Steps& steps) {
			auto done = operators::run(arguments, env, app::make_loopback_outbound(), steps);
			record_success(done.message, env);
			return std::move(done.data);
		};
	};
	lines.stop = app::site_data::request_stop;
	lines.explain = [](const std::exception& error) { return operators::step_failure(error, {}); };
	lines.report = [&env](const std::exception& error) { report_failure(operators::failure_message(error), env); };
	return app::chain::run_lines(lines, STDIN_FILENO, [](const std::string& line) { std::cout << line << std::flush; });
}

} // namespace

int main(int argc, char** argv) {
	const std::vector<std::string> arguments(argv + 1, argv + argc);
	if (arguments.size() == 2 && arguments[0] == "issue-private") return approval::issue(arguments[1]);
	const auto env = core::process_env();
	app::site_data::stop_tools_on_signal();
	try {
		if (const auto* command = json_command(arguments)) return run_json(*command, env);
		const auto message = operators::run(arguments, env, app::make_loopback_outbound()).message;
		if (arguments[0] == "register-oidc-client" || arguments[0] == "list-service-links") {
			std::cout << message << std::endl; // 秘密を含むものと、見るだけの一覧は、記録に残さない
			return 0;
		}
		const app::FileLogs logs(env);
		core::log::info(message);
		return 0;
	} catch (const std::exception& error) {
		const auto message = operators::failure_message(error);
		if (message == operators::usage()) {
			std::cerr << message << std::endl;
			return 1;
		}
		report_failure(message, env);
		return 1;
	}
}

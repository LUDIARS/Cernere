// Domain: platform-ops
// @implements SPEC-ADMIN-BOOTSTRAP
// cernere-admin: サーバの上の運用者が使う 1 回限りの操作 (使い方は operators::usage)。
// 結果は標準出力、失敗は標準エラーと終了コード 1。OIDC の client の秘密だけは画面に 1 回出し、ほかの秘密は出さない。

#include <iostream>

#include "app/logging.hpp"
#include "app/operator_tools.hpp"
#include "app/site_data.hpp"
#include "core/log.hpp"

int main(int argc, char** argv) {
	using namespace cr;
	const std::vector<std::string> arguments(argv + 1, argv + argc);
	const auto env = core::process_env();
	app::site_data::stop_tools_on_signal();
	try {
		const auto message = app::operators::run(arguments, env, app::make_loopback_outbound());
		if (arguments[0] == "register-oidc-client") {
			std::cout << message << std::endl; // 秘密を含むので、記録には残さない
			return 0;
		}
		const app::FileLogs logs(env);
		core::log::info(message);
		return 0;
	} catch (const std::exception& error) {
		const auto message = app::operators::failure_message(error);
		if (message == app::operators::usage()) {
			std::cerr << message << std::endl;
			return 1;
		}
		try {
			const app::FileLogs logs(env);
			core::log::error(message);
		} catch (const std::exception&) {
			std::cerr << message << std::endl;
		}
		return 1;
	}
}

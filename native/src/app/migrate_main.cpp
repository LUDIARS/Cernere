// cernere-migrate: migrations/*.sql を Node 版と同じ規則で適用する。
//   DATABASE_URL=postgres://... cernere-migrate [migrations ディレクトリ]
// ディレクトリを省略すると Node 版と同じ候補 (<cwd>/../migrations, /app/migrations, <cwd>/migrations) から探す。

#include <filesystem>
#include <iostream>

#include "core/env.hpp"
#include "io/migrate.hpp"
#include "io/pg.hpp"

int main(int argc, char** argv) {
	using namespace cr;
	try {
		const auto env = core::process_env();
		const std::string url = core::env_string(env, "DATABASE_URL", std::string("postgres://cernere:cernere@localhost:5432/cernere"));
		const std::filesystem::path dir = argc > 1 ? std::filesystem::path(argv[1]) : io::resolve_migrations_dir(std::filesystem::current_path());
		io::PgPoolOptions options;
		options.max_connections = 1;
		// DDL は長くなりうるので文の期限を延ばす。
		options.statement_timeout_ms = 10 * 60 * 1000;
		io::PgPool db(url, options);
		io::run_migrations(db, dir, [](const std::string& line) { std::cout << line << std::endl; });
		return 0;
	} catch (const std::exception& e) {
		std::cerr << "[migrate] fatal: " << e.what() << "\n";
		return 1;
	}
}

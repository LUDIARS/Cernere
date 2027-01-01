// Domain: persistence-migration
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 2. 内部の仕組みの棚卸し / 2.4 migration
// cernere-migrate: migrations/*.sql を Node 版と同じ規則で適用する。
//   DATABASE_URL=postgres://... [CERNERE_MIGRATIONS_SKIP=glab] cernere-migrate [migrations ディレクトリ]
//   cernere-migrate --json   標準入力の一行で項目 (directory) を受け、段の様子を一行ずつの JSON で返す
// CERNERE_MIGRATIONS_SKIP は利用先の登録状態を前提にする migration を飛ばす (migrations/consumer-migrations.json)。
// ディレクトリを省略すると Node 版と同じ候補 (<cwd>/../migrations, /app/migrations, <cwd>/migrations) から探す。

#include <filesystem>
#include <iostream>
#include <optional>
#include <string_view>

#include <unistd.h>

#include "app/chain_lines.hpp"
#include "core/env.hpp"
#include "app/install_keys.hpp"
#include "io/migrate.hpp"
#include "io/pg.hpp"
#include "lapilli/fs.hpp"

namespace {

using namespace cr;
using lapilli::json::Json;

/** 1 回の --json で適用する上限。1 つのチェーンの単位の数 (256) に収める。残りは次の実行で適用する。 */
constexpr std::size_t json_migrations_limit = 200;
constexpr std::int64_t json_timeout_ms = 60 * 60 * 1000;

struct Plan {
	std::filesystem::path dir;
	std::set<std::string> skip;
};

Plan make_plan(const core::EnvSource& env, const std::optional<std::string>& directory) {
	Plan plan;
	plan.dir = directory ? lapilli::fs::from_utf8(*directory) : io::resolve_migrations_dir(std::filesystem::current_path());
	plan.skip = io::skipped_migrations_from(plan.dir, core::env_string(env, "CERNERE_MIGRATIONS_SKIP", std::string()));
	return plan;
}

io::MigrateResult migrate(const core::EnvSource& env, const Plan& plan, std::ostream& progress, core::Steps& steps, std::size_t limit) {
	const std::string url = core::env_string(env, "DATABASE_URL", std::string("postgres://cernere:cernere@localhost:5432/cernere"));
	io::PgPoolOptions options;
	options.max_connections = 1;
	// DDL は長くなりうるので文の期限を延ばす。
	options.statement_timeout_ms = 10 * 60 * 1000;
	io::PgPool db(url, options);
	const auto run = [&] {
		return io::run_migrations(db, plan.dir, [&progress](const std::string& line) { progress << line << std::endl; }, plan.skip, steps, limit);
	};
	if (app::key_mode(env) != app::KeyMode::local) return run();
	io::PgPool coordinator(url, options);
	io::MigrateResult result{};
	app::migrate_with_local_keys(env, coordinator, [&] { result = run(); });
	return result;
}

// This path is deliberately unavailable to --json and regular server startup.
// Hold the installation lock across the empty-database check and all migration
// connections. Partial migrations cannot later be mistaken for a fresh DB.
void prepare_owner(const core::EnvSource& env, const Plan& plan) {
	const auto url = env("DATABASE_URL");
	if (!url || url->empty() || app::key_mode(env) == app::KeyMode::legacy)
		throw std::runtime_error("Explicit installation settings required");
	io::PgSession coordinator(*url);
	coordinator.transaction([&](io::Database& tx) {
		tx.query("SELECT pg_advisory_xact_lock(hashtext('cernere:first-admin:v1'))");
		if (!tx.query("SELECT 1 WHERE current_schema() IS DISTINCT FROM 'public' OR EXISTS ("
		              "SELECT 1 FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON c.relnamespace=n.oid "
		              "WHERE n.nspname NOT IN ('pg_catalog','information_schema','pg_toast') "
		              "AND c.relkind IN ('r','p','f','m','S','v'))").empty())
			throw std::runtime_error("Initial owner setup requires an empty database");
		migrate(env, plan, std::cout, core::silent_steps(), std::numeric_limits<std::size_t>::max());
		tx.query("LOCK TABLE public.users IN SHARE ROW EXCLUSIVE MODE");
		if (!tx.query("SELECT 1 FROM public.users LIMIT 1").empty())
			throw std::runtime_error("Initial owner setup refused");
		tx.query("INSERT INTO public.first_admin_setup(singleton) VALUES(true)");
		tx.query("CREATE TRIGGER cr_first_admin_gate BEFORE INSERT ON public.users "
		         "FOR EACH ROW EXECUTE FUNCTION public.cr_require_first_admin_consumed()");
	});
}

void report_failure(const std::exception& error) { std::cerr << "[migrate] fatal: " << error.what() << "\n"; }

int run_json(const core::EnvSource& env) {
	app::chain::LineCommand lines;
	lines.name = "migrate";
	lines.timeout_ms = json_timeout_ms;
	lines.cancellable = true;
	lines.prepare = [&env](const Json& fields) {
		std::optional<std::string> directory;
		for (const auto& [name, value] : fields.items()) {
			if (name != "directory" || !value.is_string()) throw std::runtime_error("only the directory field (a string) is accepted");
			directory = value.get<std::string>();
		}
		return [&env, plan = make_plan(env, directory)](core::Steps& steps) {
			const auto done = migrate(env, plan, std::cerr, steps, json_migrations_limit);
			return Json{{"applied", done.applied}, {"skipped", done.skipped_migrations}, {"remaining", done.remaining}};
		};
	};
	lines.explain = [](const std::exception& error) {
		return dynamic_cast<const io::DbError*>(&error) != nullptr ? core::StepFailure{"database-failed", true, core::StepEffect::none} : core::StepFailure{"internal"};
	};
	lines.report = report_failure;
	return app::chain::run_lines(lines, STDIN_FILENO, [](const std::string& line) { std::cout << line << std::flush; });
}

} // namespace

int main(int argc, char** argv) {
	try {
		const auto env = core::process_env();
		if (argc == 2 && std::string_view(argv[1]) == "--json") return run_json(env);
		if (argc > 1 && std::string_view(argv[1]) == "--owner-only-first-admin") {
			if (argc > 3) return 1;
			prepare_owner(env, make_plan(env, argc == 3 ? std::optional<std::string>(argv[2]) : std::nullopt));
			return 0;
		}
		const auto plan = make_plan(env, argc > 1 ? std::optional<std::string>(argv[1]) : std::nullopt);
		migrate(env, plan, std::cout, core::silent_steps(), std::numeric_limits<std::size_t>::max());
		return 0;
	} catch (const std::exception& e) {
		report_failure(e);
		return 1;
	}
}

#pragma once
// 実際の Redis / Postgres を使うテストの共通部品。必要な環境変数が無ければ 77 で終わる (ctest の skip)。
//   CR_TEST_REDIS_URL     例: redis://127.0.0.1:6379/15 (このテストは使う DB を書き換える)
//   CR_TEST_DATABASE_URL  例: postgres://cernere@127.0.0.1:55432/cernere_test (public schema を作り直す)
//   CR_MIGRATIONS_DIR     ctest が渡す (リポジトリの migrations/)

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

#include <unistd.h>

namespace cr::test {

inline std::string env_or_empty(const char* key) {
	const char* v = std::getenv(key); // NOLINT(concurrency-mt-unsafe)
	return v == nullptr ? std::string() : std::string(v);
}

struct RequireEnv {
	RequireEnv(std::initializer_list<const char*> keys) {
		for (const char* key : keys) {
			if (env_or_empty(key).empty()) {
				std::cout << "skip: " << key << " is not set\n";
				std::exit(77); // NOLINT(concurrency-mt-unsafe)
			}
		}
	}
};

// 空の DB に通るマイグレーションだけを一時ディレクトリへ写す。
// 075〜079 (GLab 統合) は本番の登録状態 (glab が active, project_data_glab がある) を前提にしており、
// 空の DB では Node のランナーでも P0001 で止まる (PORTING.md §7-8)。
inline constexpr const char* kFreshDbLastMigration = "074";

inline std::filesystem::path fresh_db_migrations_dir() {
	namespace fs = std::filesystem;
	const fs::path src = env_or_empty("CR_MIGRATIONS_DIR");
	const fs::path dst = fs::temp_directory_path() / ("cr-fresh-migrations-" + std::to_string(::getpid()));
	fs::remove_all(dst);
	fs::create_directories(dst);
	for (const auto& entry : fs::directory_iterator(src)) {
		const std::string name = entry.path().filename().string();
		if (entry.path().extension() == ".sql" && name.substr(0, 3) <= kFreshDbLastMigration) {
			fs::copy_file(entry.path(), dst / name);
		}
	}
	return dst;
}

} // namespace cr::test

// Domain: native-live-verification
#pragma once
// 実際の Redis / Postgres を使うテストの共通部品。必要な環境変数が無ければ 77 で終わる (ctest の skip)。
//   CR_TEST_REDIS_URL     例: redis://127.0.0.1:6379/15 (このテストは使う DB を書き換える)
//   CR_TEST_DATABASE_URL  例: postgres://cernere@127.0.0.1:55432/cernere_test (public schema を作り直す)
//   CR_MIGRATIONS_DIR     ctest が渡す (リポジトリの migrations/)

#include <cstdlib>
#include <iostream>
#include <string>

#include "core/env.hpp"

namespace cr::test {

inline std::string env_or_empty(const char* key) {
	// 読み出しは本体と同じ core::process_env に寄せる (環境変数を直接読む箇所を 1 つにする)。
	return core::process_env()(key).value_or(std::string());
}

struct RequireEnv {
	RequireEnv(std::initializer_list<const char*> keys) {
		for (const char* key : keys) {
			if (env_or_empty(key).empty()) {
				std::cout << "skip: " << key << " is not set\n";
				std::exit(77); // NOLINT(concurrency-mt-unsafe): スレッドを起こす前に、飛ばしたことを ctest へ伝えて終わる (§C9.4)
			}
		}
	}
};

// 空の DB で飛ばす migration のまとまり。075〜079 (GLab 統合) は利用先の登録状態 (glab が active) を前提にしており、
// 空の DB では Node のランナーでも P0001 で止まる。本番と同じく CERNERE_MIGRATIONS_SKIP=glab で飛ばす
// (migrations/consumer-migrations.json、PORTING.md §2.4)。
inline constexpr const char* kFreshDbSkip = "glab";

} // namespace cr::test

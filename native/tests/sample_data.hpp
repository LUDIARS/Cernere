// Domain: native-live-verification
#pragma once
// tests/data/*.json (Node 版の値) を読む。大きな期待値はソースに埋めず、ここから読む (RULE_CODE_CPP §C8.8)。

#include <cstddef>
#include <filesystem>
#include <string>

#include "lapilli/fs.hpp"
#include "lapilli/json.hpp"

namespace cr::test {

/** 無い・読めない・JSON でないファイルは例外 (テストは失敗する)。 */
inline lapilli::json::Json sample_data(const std::string& name) {
	constexpr std::size_t kMaxBytes = 4 * 1024 * 1024;
	return lapilli::json::parse(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(CR_TEST_DATA_DIR) / lapilli::fs::from_utf8(name), kMaxBytes));
}

} // namespace cr::test

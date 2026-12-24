// Domain: native-live-verification
// fuzz の入口 (fuzz/<module>/fuzz_*.cpp) に、置いてある入力 (corpus/) を全件流す。libFuzzer が無い環境でも動く (RULE_CODE_CPP §C3.8)。
// 見つかった入力は corpus/ に足す。途中で切れたものも流す。

#include <cstddef>
#include <cstdint>
#include <vector>

#include "lapilli/fs.hpp"
#include "lapilli/test/check.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

LAPILLI_TEST("the corpus and every prefix of it are read without a crash or an exception") {
	constexpr std::size_t kMaxBytes = 64 * 1024;
	const auto corpus = lapilli::fs::from_utf8(CR_FUZZ_CORPUS_DIR);
	const auto files = lapilli::fs::list_files_recursive(corpus);
	LAPILLI_CHECK(!files.empty());
	for (const auto& file : files) {
		const auto text = lapilli::fs::read_file_or_throw(corpus / lapilli::fs::from_utf8(file), kMaxBytes);
		for (std::size_t length = 0; length <= text.size(); ++length) {
			// 長さぴったりの領域に写し、1 バイトでも外を読めば AddressSanitizer が止める。
			const std::vector<std::uint8_t> input(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(length));
			LAPILLI_CHECK_EQ(LLVMFuzzerTestOneInput(input.data(), input.size()), 0);
		}
	}
}

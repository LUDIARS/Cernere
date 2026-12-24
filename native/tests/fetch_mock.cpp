// Domain: native-live-verification
#include "fetch_mock.hpp"

#include <stdexcept>

namespace cr::test {
MockFetch mock_fetch;
} // namespace cr::test

portus::FetchResponse portus::fetch(const std::string &url, const FetchRequest &req) {
	if (!cr::test::mock_fetch)
		throw std::runtime_error("Unexpected fetch");
	return cr::test::mock_fetch(url, req);
}

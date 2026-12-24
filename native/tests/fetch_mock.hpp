// Domain: native-live-verification
#pragma once
#include <functional>
#include <string>

#include "portus/net.hpp"

namespace cr::test {
// Each test executable supplies its own fetch symbol, so no socket is opened.
using MockFetch = std::function<portus::FetchResponse(const std::string &, const portus::FetchRequest &)>;
extern MockFetch mock_fetch;
} // namespace cr::test

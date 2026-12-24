// Domain: authentication
#pragma once
#include "app/user_session.hpp"

namespace cr::app {
// zod 4 z.string().uuid() also accepts the nil and max UUID.
inline bool is_input_uuid(std::string_view s) {
	if (!is_uuid(s)) return false;
	return s == "00000000-0000-0000-0000-000000000000" || s == "ffffffff-ffff-ffff-ffff-ffffffffffff" ||
	       (s[14] >= '1' && s[14] <= '8' && std::string_view("89abAB").find(s[19]) != std::string_view::npos);
}
} // namespace cr::app

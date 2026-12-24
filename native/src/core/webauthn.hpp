// Domain: authentication
// @implements SPEC-PASSKEY-CONTINUE
#pragma once
#include "lapilli/json.hpp"
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace cr::core::webauthn {
struct Invalid : std::runtime_error {
	using runtime_error::runtime_error;
};
struct Context {
	std::string challenge, rp;
	std::vector<std::string> origins, frames;
	bool legacy = false;
	bool allow_ed25519 = true;
};
struct Credential {
	std::string id, cose, aaguid;
	std::uint32_t counter;
	bool multi, backed_up;
};
using lapilli::json::Json;
Credential registration(const Json &response, const Context &);
std::uint32_t assertion(const Json &response, const Context &, std::string_view cose, std::int64_t counter);
} // namespace cr::core::webauthn

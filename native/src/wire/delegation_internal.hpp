// Domain: service-link
#pragma once

#include "wire/delegation.hpp"
#include "app/input_uuid.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"

namespace cr::wire::delegation {

inline void require(bool ok, int status = 403) {
	if (!ok) throw app::AppError(status, "Delegation refused");
}

inline bool uuid(const std::string& value) {
	return app::is_input_uuid(value) && value[14] >= '1' && value[14] <= '8' &&
	       value.find_first_not_of("0123456789abcdef-") == std::string::npos;
}

inline bool digest(const std::string& value) {
	return value.size() == 64 && value.find_first_not_of("0123456789abcdef") == std::string::npos;
}

inline std::string field(const Json& body, const char* key) {
	const auto it = body.find(key);
	require(it != body.end() && it->is_string(), 400);
	return it->get<std::string>();
}

inline bool ordinary(const std::string& scope) {
	return scope == "nexus:connect" || scope == "nexus:read" || scope == "nexus:delegate";
}

inline Json verified(const core::paseto::Keyset& keys, const std::string& token, const std::string& audience,
                     const std::string& kind) {
	try {
		core::paseto::ConsumeOptions options;
		options.now_ms = core::now_ms();
		options.audience = audience;
		auto claims = core::paseto::verify_claims(token, keys.public_key, options);
		require(claims.at("kind") == kind && claims.at("kid") == keys.kid, 401);
		return claims;
	} catch (const std::exception&) {
		throw app::AppError(401, "Invalid delegation proof");
	}
}

template<class F>
void transaction(io::Database& db, F execute) {
	try {
		db.transaction(execute);
	} catch (const app::AppError&) {
		throw;
	} catch (const io::DbError& error) {
		if (error.sqlstate() == "23505" || error.sqlstate() == "40001" || error.sqlstate() == "40P01")
			throw app::AppError(409, "Delegation conflict");
		throw app::AppError(503, "Delegation unavailable");
	} catch (const std::exception&) {
		throw app::AppError(503, "Delegation unavailable");
	}
}

struct Authority::Link {
	std::weak_ptr<const celeritas::ConnectionState> connection;
	std::string id, service, fingerprint, generation;
	std::atomic<Clock::time_point> until{};
	bool live() const {
		const auto active = connection.lock();
		return active && active->open() && Clock::now() < until.load();
	}
};

struct Authority::Grant {
	Json consent;
	std::string channel_id;
	std::int64_t epoch, expires;
	std::shared_ptr<Link> link;
	void check() const {
		require(link && link->live() && core::now_ms() < expires, 401);
	}
};

inline constexpr auto consent_audience = "urn:cernere:delegation:v1";

} // namespace cr::wire::delegation

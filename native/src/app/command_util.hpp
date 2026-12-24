// Domain: websocket-transport
// @spec WebSocket プロトコル / エラー応答
#pragma once
// /auth モジュールの実装で共有する小さな補助 (commands.ts の requireStr / optStr など)。

#include <string>

#include "app/user_session.hpp"
#include "io/pg.hpp"

namespace cr::app::cmd {
inline std::string deletion_target(const Json& p, const std::string& self) {
	if (p.contains("userId") && p.at("userId").is_string()) {
		auto id = p.at("userId").get<std::string>();
		if (!id.empty()) return id;
	}
	return self;
}

inline std::string iso(const std::string& column) {
	return "to_char(" + column + " AT TIME ZONE 'UTC', 'YYYY-MM-DD\"T\"HH24:MI:SS.MS\"Z\"')";
}

inline Json parse_jsonb(const io::PgValue& v) {
	if (!v) return nullptr;
	return lapilli::json::parse(*v);
}

inline Json nullable(const io::PgValue& v) { return v ? Json(*v) : Json(nullptr); }

/** JS の真偽 (if (value))。 */
inline bool js_truthy(const Json& v) {
	if (v.is_null()) return false;
	if (v.is_boolean()) return v.get<bool>();
	if (v.is_number_integer()) return v.get<long long>() != 0;
	if (v.is_number()) {
		const double d = v.get<double>();
		return d != 0 && d == d;
	}
	if (v.is_string()) return !v.get_ref<const std::string&>().empty();
	return true; // object / array
}

/** requireStr (commands.ts): 空でない文字列でなければ 400 "<key> is required"。 */
inline std::string require_str(const Json& p, const char* key) {
	if (p.is_object()) {
		const auto it = p.find(key);
		if (it != p.end() && it->is_string() && !it->get_ref<const std::string&>().empty()) return it->get<std::string>();
	}
	throw AppError(400, std::string(key) + " is required");
}

inline const Json* field(const Json& p, const char* key) {
	if (!p.is_object()) return nullptr;
	const auto it = p.find(key);
	return it == p.end() ? nullptr : &*it;
}

} // namespace cr::app::cmd

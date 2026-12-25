// Domain: authentication
// app/auth_http の classify_error (app.ts classifyError と同じ分け方) と hash_refresh_token。

#include "app/auth_http.hpp"
#include "app/user_session.hpp"
#include "io/pg.hpp"
#include "lapilli/test/check.hpp"

using cr::app::AppError;
using cr::app::classify_error;

LAPILLI_TEST("AppError keeps its status and code; unknown status becomes 500") {
	auto c = classify_error(AppError(401, "Invalid or expired token"), false);
	LAPILLI_CHECK_EQ(c.status, 401);
	LAPILLI_CHECK_EQ(c.message, std::string("Invalid or expired token"));
	c = classify_error(AppError(401, "x", "device_revoked"), false);
	LAPILLI_CHECK_EQ(c.code, std::string("device_revoked"));
	c = classify_error(AppError(410, "retired", "login_method_retired"), false);
	LAPILLI_CHECK_EQ(c.status, 410);
	LAPILLI_CHECK_EQ(c.message, std::string("retired"));
	LAPILLI_CHECK_EQ(c.code, std::string("login_method_retired"));
	LAPILLI_CHECK_EQ(classify_error(AppError(413, "too large"), false).status, 413);
	c = classify_error(AppError(502, "upstream detail", "alert_target_unreachable"), false);
	LAPILLI_CHECK_EQ(c.status, 502);
	LAPILLI_CHECK_EQ(c.message, std::string("Internal server error"));
	LAPILLI_CHECK_EQ(c.code, std::string("alert_target_unreachable"));
	c = classify_error(AppError(418, "teapot"), false);
	LAPILLI_CHECK_EQ(c.status, 500);
	LAPILLI_CHECK_EQ(c.message, std::string("teapot"));
	c = classify_error(AppError(503, "redis down"), false);
	LAPILLI_CHECK_EQ(c.message, std::string("Internal server error"));
	c = classify_error(AppError(503, "redis down"), true);
	LAPILLI_CHECK_EQ(c.message, std::string("redis down"));
}

LAPILLI_TEST("database errors never leak their text") {
	const auto c = classify_error(cr::io::DbError("Failed query: SELECT ... Unauthorized", "22P02"), true);
	LAPILLI_CHECK_EQ(c.status, 500);
	LAPILLI_CHECK_EQ(c.message, std::string("Internal server error"));
}

LAPILLI_TEST("plain errors are classified by their text") {
	const auto status = [](const char* msg) { return classify_error(std::runtime_error(msg), false).status; };
	LAPILLI_CHECK_EQ(status("Unauthorized: Invalid client credentials"), 401);
	LAPILLI_CHECK_EQ(status("forbidden here"), 403);
	LAPILLI_CHECK_EQ(status("User not found"), 404);
	LAPILLI_CHECK_EQ(status("Rate limit exceeded"), 429);
	LAPILLI_CHECK_EQ(status("refreshToken is required"), 400);
	LAPILLI_CHECK_EQ(status("Password must be at least 8"), 400);
	LAPILLI_CHECK_EQ(status("Invalid or expired refresh token"), 400);
	LAPILLI_CHECK_EQ(status("Invalid auth code"), 400);
	LAPILLI_CHECK_EQ(status("boom"), 500);
	LAPILLI_CHECK_EQ(classify_error(std::runtime_error("boom"), false).message, std::string("Internal server error"));
	LAPILLI_CHECK_EQ(classify_error(std::runtime_error("boom"), true).message, std::string("boom"));
}

LAPILLI_TEST("hash_refresh_token is sha256 hex") {
	LAPILLI_CHECK_EQ(cr::app::hash_refresh_token("abc"),
	                 std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
}

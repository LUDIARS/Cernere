// Domain: platform-ops
#include "core/time.hpp"

#include <chrono>
#include <cstdio>

namespace cr::core {

namespace {

// 暦日 → エポックからの日数 (Howard Hinnant の days_from_civil)。
std::int64_t days_from_civil(std::int64_t y, unsigned m, unsigned d) {
	y -= m <= 2 ? 1 : 0;
	const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
	const auto yoe = static_cast<unsigned>(y - era * 400);
	const unsigned doy = (153 * (m + (m > 2 ? static_cast<unsigned>(-3) : 9)) + 2) / 5 + d - 1;
	const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

bool read_digits(std::string_view text, std::size_t pos, std::size_t count, int& out) {
	if (pos + count > text.size()) return false;
	int value = 0;
	for (std::size_t i = 0; i < count; ++i) {
		const char c = text[pos + i];
		if (c < '0' || c > '9') return false;
		value = value * 10 + (c - '0');
	}
	out = value;
	return true;
}

} // namespace

std::int64_t now_ms() {
	using namespace std::chrono;
	return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string to_iso8601(std::int64_t ms) {
	using namespace std::chrono;
	const sys_time<milliseconds> tp{milliseconds{ms}};
	const auto day = floor<days>(tp);
	const year_month_day ymd{day};
	const hh_mm_ss hms{tp - day};
	char buf[32];
	std::snprintf(buf, sizeof buf, "%04d-%02u-%02uT%02d:%02d:%02d.%03dZ", static_cast<int>(ymd.year()),
	              static_cast<unsigned>(ymd.month()), static_cast<unsigned>(ymd.day()),
	              static_cast<int>(hms.hours().count()), static_cast<int>(hms.minutes().count()),
	              static_cast<int>(hms.seconds().count()), static_cast<int>(hms.subseconds().count()));
	return buf;
}

std::optional<std::int64_t> parse_iso8601(std::string_view text) {
	int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0, frac = 0;
	if (!read_digits(text, 0, 4, y) || text.size() < 20 || text[4] != '-' || !read_digits(text, 5, 2, mo) ||
	    text[7] != '-' || !read_digits(text, 8, 2, d) || text[10] != 'T' || !read_digits(text, 11, 2, h) ||
	    text[13] != ':' || !read_digits(text, 14, 2, mi) || text[16] != ':' || !read_digits(text, 17, 2, s)) {
		return std::nullopt;
	}
	std::size_t pos = 19;
	if (pos < text.size() && text[pos] == '.') {
		if (!read_digits(text, pos + 1, 3, frac)) return std::nullopt;
		pos += 4;
	}
	const std::string_view zone = text.substr(pos);
	if (zone != "Z" && zone != "+00:00") return std::nullopt;
	if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 59) return std::nullopt;
	const std::int64_t days = days_from_civil(y, static_cast<unsigned>(mo), static_cast<unsigned>(d));
	return ((days * 24 + h) * 60 + mi) * 60'000LL + s * 1000LL + frac;
}

} // namespace cr::core

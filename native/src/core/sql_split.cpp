// Domain: persistence-migration
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 2. 内部の仕組みの棚卸し / 2.4 migration
#include "core/sql_split.hpp"

#include <array>

#include "lapilli/text.hpp"

namespace cr::core::sql {

namespace {

bool is_tag_start(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
bool is_tag_char(char c) { return is_tag_start(c) || (c >= '0' && c <= '9'); }

// 文字列 / 識別子のクォート: quote で閉じる。2 つ続けば escape。閉じなければ末尾まで。
std::size_t skip_quoted(std::string_view s, std::size_t i, char quote) {
	std::size_t j = i + 1;
	while (j < s.size()) {
		if (s[j] == quote) {
			if (j + 1 < s.size() && s[j + 1] == quote) {
				j += 2;
				continue;
			}
			return j + 1;
		}
		++j;
	}
	return j;
}

std::string strip_leading_comments(const std::string& raw) {
	const auto lines = lapilli::text::split(raw, '\n');
	std::size_t i = 0;
	while (i < lines.size()) {
		const std::string trimmed = lapilli::text::js_trim(lines[i]);
		if (trimmed.empty() || trimmed.rfind("--", 0) == 0) {
			++i;
			continue;
		}
		break;
	}
	std::string rest;
	for (std::size_t k = i; k < lines.size(); ++k) {
		if (k > i) rest += '\n';
		rest += lines[k];
	}
	return lapilli::text::js_trim(rest);
}

} // namespace

std::vector<std::string> split_statements(std::string_view s) {
	std::vector<std::string> raw;
	std::string buf;
	std::size_t i = 0;
	const std::size_t n = s.size();
	while (i < n) {
		const char c = s[i];
		const char next = i + 1 < n ? s[i + 1] : '\0';
		if (c == '-' && next == '-') {
			const auto eol = s.find('\n', i);
			const std::size_t end = eol == std::string_view::npos ? n : eol + 1;
			buf.append(s.substr(i, end - i));
			i = end;
			continue;
		}
		if (c == '/' && next == '*') {
			int depth = 1;
			std::size_t j = i + 2;
			while (j < n && depth > 0) {
				if (s[j] == '/' && j + 1 < n && s[j + 1] == '*') {
					++depth;
					j += 2;
				} else if (s[j] == '*' && j + 1 < n && s[j + 1] == '/') {
					--depth;
					j += 2;
				} else {
					++j;
				}
			}
			buf.append(s.substr(i, j - i));
			i = j;
			continue;
		}
		if (c == '\'' || c == '"') {
			const std::size_t j = skip_quoted(s, i, c);
			buf.append(s.substr(i, j - i));
			i = j;
			continue;
		}
		if (c == '$') {
			// ^\$([A-Za-z_][A-Za-z0-9_]*)?\$
			std::size_t j = i + 1;
			if (j < n && is_tag_start(s[j])) {
				++j;
				while (j < n && is_tag_char(s[j])) ++j;
			}
			if (j < n && s[j] == '$') {
				const std::string_view tag = s.substr(i, j + 1 - i);
				const std::size_t start = i + tag.size();
				const auto close = s.find(tag, start);
				const std::size_t end = close == std::string_view::npos ? n : close + tag.size();
				buf.append(s.substr(i, end - i));
				i = end;
				continue;
			}
		}
		if (c == ';') {
			raw.push_back(std::move(buf));
			buf.clear();
			++i;
			continue;
		}
		buf += c;
		++i;
	}
	if (!buf.empty()) raw.push_back(std::move(buf));

	std::vector<std::string> out;
	for (const auto& stmt : raw) {
		std::string cleaned = strip_leading_comments(stmt);
		if (!cleaned.empty()) out.push_back(std::move(cleaned));
	}
	return out;
}

bool is_ignorable_migration_error(std::string_view sqlstate) {
	static constexpr std::array<std::string_view, 7> codes = {"42P07", "42701", "42710", "42P06", "42P04", "23505", "42P16"};
	for (const auto code : codes) {
		if (code == sqlstate) return true;
	}
	return false;
}

std::string migration_version(std::string_view file) {
	std::string out(file);
	const auto pos = out.find(".sql");
	if (pos != std::string::npos) out.erase(pos, 4);
	return out;
}

} // namespace cr::core::sql

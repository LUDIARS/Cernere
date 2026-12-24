// Domain: configuration-secrets
// @spec Cernere 設定キー リファレンス / アプリケーション (config.ts)
#include "core/env.hpp"

#include <cstdlib>

namespace cr::core {

EnvSource process_env() {
	return [](const std::string& key) -> std::optional<std::string> {
		// getenv は読むだけ。setenv と並行しない起動時にだけ呼ぶ。
		const char* value = std::getenv(key.c_str()); // NOLINT(concurrency-mt-unsafe): 環境変数を書き換える処理は無く、読むだけ (§C9.4)
		if (value == nullptr) return std::nullopt;
		return std::string(value);
	};
}

std::string env_string(const EnvSource& env, const std::string& key, const std::optional<std::string>& fallback) {
	if (auto value = env(key)) return *value;
	if (fallback) return *fallback;
	throw ConfigError("Required environment variable " + key + " is not set");
}

bool env_bool(const EnvSource& env, const std::string& key, bool fallback) {
	const auto value = env(key);
	if (!value || value->empty()) return fallback;
	return *value == "true" || *value == "1";
}

long long env_int(const EnvSource& env, const std::string& key, long long fallback, long long min, long long max) {
	const auto value = env(key);
	if (!value) return fallback;
	const std::string& text = *value;
	// 符号と数字だけを受け付ける (Node の parseInt は "80abc" を 80 と読むが、設定の誤りを隠すので拒否する)。
	std::size_t i = 0;
	bool negative = false;
	if (i < text.size() && (text[i] == '-' || text[i] == '+')) negative = text[i++] == '-';
	if (i == text.size()) throw ConfigError(key + " must be an integer between " + std::to_string(min) + " and " + std::to_string(max));
	long long result = 0;
	for (; i < text.size(); ++i) {
		const char c = text[i];
		if (c < '0' || c > '9' || result > (max + 1) / 10 + 1) {
			throw ConfigError(key + " must be an integer between " + std::to_string(min) + " and " + std::to_string(max));
		}
		result = result * 10 + (c - '0');
	}
	if (negative) result = -result;
	if (result < min || result > max) {
		throw ConfigError(key + " must be an integer between " + std::to_string(min) + " and " + std::to_string(max));
	}
	return result;
}

} // namespace cr::core

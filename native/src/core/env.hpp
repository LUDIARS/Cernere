// Domain: configuration-secrets
// @spec Cernere 設定キー リファレンス / アプリケーション (config.ts)
#pragma once
// 環境変数の読み出し (server/src/config.ts の env / envBool と同じ規則)。
// テストから差し替えられるよう、読み出し元を EnvSource として渡す。

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>

namespace cr::core {

using EnvSource = std::function<std::optional<std::string>(const std::string&)>;

/** プロセスの環境変数 (std::getenv)。 */
EnvSource process_env();

class ConfigError : public std::runtime_error {
public:
    explicit ConfigError(const std::string& what) : std::runtime_error(what) {}
};

/** config.ts の env(key, fallback): 未設定なら fallback、fallback も無ければ ConfigError。空文字は設定扱い。 */
std::string env_string(const EnvSource& env, const std::string& key, const std::optional<std::string>& fallback);
/** config.ts の envBool: 未設定・空なら fallback、"true" / "1" だけが真。 */
bool env_bool(const EnvSource& env, const std::string& key, bool fallback = false);
/** parseInt(env(key, fallback), 10) 相当だが、整数として全体を読めなければ ConfigError (無言の NaN にしない)。 */
long long env_int(const EnvSource& env, const std::string& key, long long fallback, long long min, long long max);

} // namespace cr::core

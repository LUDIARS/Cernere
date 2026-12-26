// Domain: service-link
// @spec サービス間の接続の API / service-link.command
#pragma once
// サービスが自分の資格で呼ぶ操作を、サービス間の接続から動かす。処理は /ws/project と HTTP の口と同じものを使い、結果も同じになる。
//
// - `service` は `POST /api/auth/service/<action>`、`identity` は施設ごとの一括の読み取りと、同意の取り消し。
// - ほかの module は `/ws/project` の操作。

#include <cstdint>
#include <string>

#include "app/auth_http.hpp"
#include "app/project_dispatch.hpp"

namespace cr::wire {

/** 呼んだサービスの登録。接続と資格で確かめたもの。 */
struct CommandCaller {
	std::string project_key, client_id;
	std::int64_t generation = 0;
};

struct CommandRequest {
	std::string module, action;
	std::string payload; // JSON。空なら {}
};

struct CommandOutcome {
	std::string result; // JSON。失敗なら空
	std::string code;   // 失敗の種類。成功なら空
	std::string message{};
	bool retryable = false;
	[[nodiscard]] bool ok() const { return code.empty(); }
};

// Thread-safety: thread-safe。渡した物は、これより長く生かす。
class ServiceCommands {
public:
	/** deps の projects と external が要る。 */
	ServiceCommands(const app::AuthDeps& deps, const app::ProjectDispatcher& dispatcher) : deps_(deps), dispatcher_(dispatcher) {}
	/** 登録が今も有効か、世代が同じかを、要求ごとに DB で確かめる。失敗は CommandOutcome で返し、例外を出さない。 */
	[[nodiscard]] CommandOutcome run(const CommandCaller& caller, const CommandRequest& request) const noexcept;

private:
	[[nodiscard]] app::Json perform(const CommandCaller& caller, const CommandRequest& request, const app::Json& payload) const;

	app::AuthDeps deps_;
	const app::ProjectDispatcher& dispatcher_;
};

} // namespace cr::wire

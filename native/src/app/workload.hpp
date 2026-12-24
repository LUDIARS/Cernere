// Domain: workload-authority
// @implements SPEC-WORKLOAD-AUTHORITY
#pragma once
// workload (利用者でなく、動いているサービスそのもの) の権限 (server/src/workload/、http/workload-*.ts、SPEC-WORKLOAD-AUTHORITY)。
//
// 管理者が登録した workload が client_id / client_secret で 60 秒の token を取り、受け取った側が Cernere に問い合わせて確かめる。
// token は DB にハッシュだけを置き、確かめるたびに登録・鍵・許可・token の失効を見直す (判定を覚えておかない)。
// 発行と確認は専用の TLS の待受 (WorkloadListener) だけで受け、ふつうの待受では常に 403。

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "app/http_reply.hpp"
#include "app/session_store.hpp"

namespace cr::app {
class Dispatcher;
}

namespace cr::app::workload {

// ── 入力 (失敗は 400) ──

/** {id, publicKeyPem}。公開鍵は Ed25519 の SPKI だけで、書き方を揃えて返す (秘密鍵の PEM は断る)。 */
Json parse_registration(const Json& input);
/** {subject, audience, action, resource[, keys]}。action ごとに決まった resource の形だけを通す。keys は vault だけで、重複を除いて並べる。 */
Json parse_grant(const Json& input);

// ── 判定 ──

struct Principal {
	std::string id, client_id, client_secret_hash;
	bool revoked = false;
};
struct Key {
	std::string id, subject, public_key_pem;
	bool revoked = false;
};
struct Grant {
	std::string id, subject, audience, action, resource;
	Json keys; // 配列か null
	bool revoked = false;
};
struct Token {
	std::string id, subject, audience, key_id, grant_id;
	std::int64_t issued_at = 0, expires_at = 0;
	bool revoked = false;
};
struct Snapshot {
	Principal subject, target;
	Key key, target_key;
	Grant grant;
	Token token;
};
/** どれか 1 つでも失効・食い違い・期限外なら null。 */
Json claims(const Snapshot& snapshot, std::int64_t now);

/** {client_id, client_secret, audience, action, resource} → {access_token}。 */
Json issue(io::Database& db, const Json& input, std::int64_t now);
/** 受け取った側 (audience) が確かめる: {client_id, client_secret, audience, token} → {active[, claims]}。 */
Json introspect(io::Database& db, const Json& input, std::int64_t now);

// ── 入口 ──

/** /api/workload/token・/api/workload/introspect か。 */
bool is_route(const front::Request& request);
/** ふつうの待受での応答 (常に 403)。 */
front::Response refuse_plain(const Config& config);
/** TLS の待受での 1 要求。経路以外は 404。例外を投げない。 */
front::Response handle(io::Database& db, SessionStore& sessions, const Config& config, const front::Request& request);

/** 証明書を読んで待ち受ける、workload 専用の TLS の受け口。 */
class WorkloadListener {
public:
	WorkloadListener(io::Database& db, SessionStore& sessions, const Config& config);
	~WorkloadListener();
	WorkloadListener(const WorkloadListener&) = delete;
	WorkloadListener& operator=(const WorkloadListener&) = delete;

	/** 待ち受けたポートを返す。失敗は例外。 */
	unsigned short listen(const std::string& host, unsigned short port);
	void start();
	void stop();

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

/** /auth の module "workload_authority" (system admin だけ)。 */
void register_commands(Dispatcher& dispatcher);

} // namespace cr::app::workload

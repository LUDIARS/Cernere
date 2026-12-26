// Domain: service-link
// @spec サービス間の接続の API / 登録と失効
#include "app/service_keys.hpp"

#include <initializer_list>
#include <string>
#include <utility>

#include "app/command_util.hpp"
#include "app/dispatch.hpp"
#include "app/input_uuid.hpp"
#include "app/onsite.hpp"
#include "portus/tls_mutual.hpp"

namespace cr::app::service_keys {

namespace {

constexpr int usable_keys = 2;   // 入れ替えの間だけ 2 つになる
constexpr int lasts_days = 400;  // 年に 1 度の入れ替えに、1 か月の余裕を足した長さ

/** 決めた項目だけを受ける。知らない項目があれば断る。 */
void require_only(const Json& p, std::initializer_list<const char*> keys) {
	std::size_t known = 0;
	for (const char* key : keys) known += p.is_object() && p.contains(key) ? 1 : 0;
	if (!p.is_object() || p.size() != known) throw AppError(400, "Unknown field");
}

bool flag(const Json& p, const char* key) {
	const auto* value = cmd::field(p, key);
	if (value == nullptr || !value->is_boolean()) throw AppError(400, std::string(key) + " must be a boolean");
	return value->get<bool>();
}

/** 有効な登録を、ほかの変更と重ならないように押さえる。 */
void lock_project(io::Database& tx, const std::string& key) {
	if (tx.query("SELECT 1 FROM managed_projects WHERE key = $1 AND is_active FOR UPDATE", {key}).empty()) throw AppError(404, "Project not found");
}

} // namespace

Json register_key(io::Database& db, const std::string& project, const std::string& given, const std::optional<std::string>& by) {
	// 秘密鍵を送られても、公開鍵として読めないので断る。
	const auto fingerprint = given.size() <= 4096 ? portus::tls_public_key_sha256(given) : std::nullopt;
	if (!fingerprint) throw AppError(400, "An Ed25519 public key (PEM) is required");
	const auto pem = normalize_ed25519_public_key(given);
	const auto id = random_uuid();
	Json out{{"id", id}, {"fingerprint", *fingerprint}};
	db.transaction([&](io::Database& tx) {
		lock_project(tx, project);
		if (!tx.query("SELECT 1 FROM service_transport_keys WHERE fingerprint = $1", {*fingerprint}).empty()) throw AppError(409, "The key is already registered");
		if (tx.query("SELECT 1 FROM service_transport_keys WHERE project_key = $1 AND revoked_at IS NULL AND expires_at > now()", {project}).size() >= usable_keys) {
			throw AppError(409, "Revoke an old key first");
		}
		const auto rows = tx.query("INSERT INTO service_transport_keys (id, project_key, fingerprint, public_key_pem, created_by, expires_at) "
		                           "VALUES ($1, $2, $3, $4, $5, now() + make_interval(days => $6::int)) RETURNING " +
		                               cmd::iso("expires_at"),
		                           {id, project, *fingerprint, pem, by, std::to_string(lasts_days)});
		out["expiresAt"] = *rows.rows[0][0];
	});
	return out;
}

std::string revoke_key(io::Database& db, const std::string& id) {
	if (!is_input_uuid(id)) throw AppError(404, "Key not found");
	const auto rows = db.query("UPDATE service_transport_keys SET revoked_at = coalesce(revoked_at, now()) WHERE id = $1 RETURNING project_key", {id});
	if (rows.empty()) throw AppError(404, "Key not found");
	return *rows.rows[0][0];
}

void allow(io::Database& db, const std::string& from, const std::string& to, bool allowed) {
	if (from == to) throw AppError(400, "from and to must differ");
	db.transaction([&](io::Database& tx) {
		for (const auto& key : {std::min(from, to), std::max(from, to)}) lock_project(tx, key);
		const auto set = [&tx](const std::string& a, const std::string& b, bool active) {
			tx.query("INSERT INTO relay_pairs (from_project_key, to_project_key, bidirectional, is_active) VALUES ($1, $2, false, $3) "
			         "ON CONFLICT (from_project_key, to_project_key) DO UPDATE SET bidirectional = false, is_active = $3, updated_at = now()",
			         {a, b, active ? "true" : "false"});
		};
		const auto both = tx.query("SELECT 1 FROM relay_pairs WHERE is_active AND bidirectional AND "
		                           "((from_project_key = $1 AND to_project_key = $2) OR (from_project_key = $2 AND to_project_key = $1))",
		                           {from, to});
		if (!both.empty()) set(to, from, true);
		set(from, to, allowed);
	});
}

Json list(io::Database& db) {
	const auto rows = db.query(
	    "SELECT coalesce(jsonb_agg(jsonb_build_object('id', id, 'projectKey', project_key, 'fingerprint', fingerprint, 'createdAt', " + cmd::iso("created_at") +
	    ", 'expiresAt', " + cmd::iso("expires_at") + ", 'revokedAt', " + cmd::iso("revoked_at") +
	    ", 'usable', revoked_at IS NULL AND expires_at > now()) ORDER BY project_key, created_at), '[]')::text, "
	    "(SELECT coalesce(jsonb_agg(jsonb_build_object('from', from_project_key, 'to', to_project_key, 'bidirectional', bidirectional) "
	    "ORDER BY from_project_key, to_project_key), '[]') FROM relay_pairs WHERE is_active)::text FROM service_transport_keys");
	return Json{{"keys", cmd::parse_jsonb(rows.rows.at(0)[0])}, {"pairs", cmd::parse_jsonb(rows.rows.at(0)[1])}};
}

void register_commands(Dispatcher& d) {
	d.declare_module("service_link", "Unknown service link action", false);
	const auto admin = [&d](const std::string& action, CommandHandler handler) {
		d.add("service_link", action, [handler = std::move(handler)](CommandContext& ctx, const Json& p) {
			if (!is_effective_admin(ctx.db, ctx.user_id)) throw AppError(403, "System admin required");
			return handler(ctx, p);
		});
	};
	admin("register_key", [](CommandContext& ctx, const Json& p) {
		require_only(p, {"projectKey", "publicKeyPem"});
		return register_key(ctx.db, cmd::require_str(p, "projectKey"), cmd::require_str(p, "publicKeyPem"), ctx.user_id);
	});
	admin("revoke_key", [](CommandContext& ctx, const Json& p) {
		require_only(p, {"id"});
		revoke_key(ctx.db, cmd::require_str(p, "id"));
		return Json{{"revoked", true}};
	});
	admin("allow", [](CommandContext& ctx, const Json& p) {
		require_only(p, {"from", "to", "allowed"});
		const bool allowed = flag(p, "allowed");
		allow(ctx.db, cmd::require_str(p, "from"), cmd::require_str(p, "to"), allowed);
		return Json{{"allowed", allowed}};
	});
	admin("list", [](CommandContext& ctx, const Json& p) {
		require_only(p, {});
		return list(ctx.db);
	});
}

} // namespace cr::app::service_keys

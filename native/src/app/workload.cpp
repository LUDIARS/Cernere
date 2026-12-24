// Domain: workload-authority
// @implements SPEC-WORKLOAD-AUTHORITY
#include "app/workload.hpp"

#include <algorithm>
#include <regex>
#include <set>

#include "app/auth_http.hpp"
#include "app/command_util.hpp"
#include "app/dispatch.hpp"
#include "app/input_uuid.hpp"
#include "app/onsite.hpp"
#include "core/bcrypt.hpp"
#include "core/client_ip.hpp"
#include "core/log.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"

namespace cr::app::workload {

namespace {

constexpr std::int64_t token_ttl_ms = 60'000;

// ── 入力の検査 (zod の strict と同じく、知らない項目があれば断る) ──

class Input {
public:
	Input(const Json& value, const char* message, std::initializer_list<const char*> required, const char* optional = nullptr) : value_(value), message_(message) {
		require(value.is_object());
		std::size_t known = 0;
		for (const char* key : required) {
			require(value.contains(key));
			++known;
		}
		if (optional != nullptr && value.contains(optional)) ++known;
		require(value.size() == known);
	}
	void require(bool ok) const {
		if (!ok) throw AppError(400, message_);
	}
	[[nodiscard]] std::string text(const char* key, std::size_t min, std::size_t max) const { return text(value_.at(key), min, max); }
	[[nodiscard]] std::string text(const Json& value, std::size_t min, std::size_t max) const {
		require(value.is_string());
		auto out = value.get<std::string>();
		const auto length = lapilli::text::js_length(out);
		require(length >= min && length <= max);
		return out;
	}
	/** "site/service" の形の名前。 */
	[[nodiscard]] std::string id(const char* key) const {
		static const std::regex shape("[a-z0-9][a-z0-9._-]*/[a-z0-9][a-z0-9._-]*");
		auto out = text(key, 1, 128);
		require(std::regex_match(out, shape));
		return out;
	}
	[[nodiscard]] std::string uuid(const char* key) const {
		auto out = text(key, 36, 36);
		require(is_input_uuid(out));
		return out;
	}

private:
	const Json& value_;
	const char* message_;
};

/** 公開鍵の枠だけを通す。秘密鍵の PEM からも公開鍵は作れてしまうので、読む前に確かめる。 */
bool is_public_key_frame(const std::string& pem) {
	const std::string begin = "-----BEGIN PUBLIC KEY-----", end = "-----END PUBLIC KEY-----";
	const auto text = lapilli::text::js_trim_end(pem);
	if (!text.starts_with(begin) || !text.ends_with(end) || text.size() < begin.size() + end.size()) return false;
	std::string_view body(text);
	body = body.substr(begin.size(), body.size() - begin.size() - end.size());
	if (body.starts_with("\r\n")) {
		body.remove_prefix(2);
	} else if (body.starts_with('\n')) {
		body.remove_prefix(1);
	} else {
		return false;
	}
	if (!body.ends_with('\n')) return false;
	body.remove_suffix(1);
	return !body.empty() && std::all_of(body.begin(), body.end(), [](char c) {
		return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || std::string_view("+/=\r\n").contains(c);
	});
}

// ── 記録 ────────────────────────────────────────────────────

/** 1 つの SQL で、その時点の全部を読む。subject は別名 s・相手は t。 */
const std::string snapshot_columns = "SELECT s.id, s.client_id, s.revoked_at IS NOT NULL, t.id, t.client_id, t.revoked_at IS NOT NULL, "
                                     "k.id, k.subject, k.public_key_pem, k.revoked_at IS NOT NULL, tk.id, tk.subject, tk.revoked_at IS NOT NULL, "
                                     "g.id, g.subject, g.audience, g.action, g.resource, g.keys::text, g.revoked_at IS NOT NULL";
const std::string snapshot_joins = " JOIN workload_principals s ON s.id = x.subject JOIN workload_principals t ON t.id = x.audience "
                                   "JOIN workload_keys tk ON tk.subject = t.id ";

Snapshot read_snapshot(const std::vector<io::PgValue>& r) {
	const auto yes = [&r](std::size_t i) { return r[i] == "t"; };
	Snapshot s;
	s.subject = {*r[0], *r[1], {}, yes(2)};
	s.target = {*r[3], *r[4], {}, yes(5)};
	s.key = {*r[6], *r[7], *r[8], yes(9)};
	s.target_key = {*r[10], *r[11], {}, yes(12)};
	s.grant = {*r[13], *r[14], *r[15], *r[16], *r[17], cmd::parse_jsonb(r[18]), yes(19)};
	return s;
}

Principal authenticate(io::Database& db, const std::string& client_id, const std::string& secret) {
	const auto rows = db.query("SELECT id, client_id, client_secret_hash, revoked_at IS NOT NULL FROM workload_principals WHERE client_id = $1 LIMIT 1", {client_id});
	if (rows.empty() || rows.rows[0][3] == "t" || !core::bcrypt::compare(secret, *rows.rows[0][2])) throw AppError(401, "Invalid workload credentials");
	const auto& r = rows.rows[0];
	return {*r[0], *r[1], *r[2], false};
}

const char* const bad_request = "Invalid workload request";

} // namespace

Json parse_registration(const Json& input) {
	const Input in(input, "Invalid workload registration", {"id", "publicKeyPem"});
	const auto id = in.id("id"), pem = in.text("publicKeyPem", 0, 4096);
	if (!is_public_key_frame(pem)) throw AppError(400, "An Ed25519 SPKI public key is required");
	return Json{{"id", id}, {"publicKeyPem", normalize_ed25519_public_key(pem)}};
}

Json parse_grant(const Json& input) {
	const Input in(input, "Invalid workload grant", {"subject", "audience", "action", "resource"}, "keys");
	const auto subject = in.id("subject"), audience = in.id("audience"), action = in.text("action", 1, 128), resource = in.text("resource", 1, 256);
	static const std::regex service("service:[A-Za-z0-9][A-Za-z0-9._-]*"), thread("thread:[0-9]{1,20}:[0-9]{1,20}"),
	    repository("repository:[A-Za-z0-9._-]+/[A-Za-z0-9._-]+"), operation("operation:(update|restart|deploy|reflect|start|stop|bootstrap|data-export|data-import)");
	const auto is = [&resource](const std::regex& shape) { return std::regex_match(resource, shape); };
	const bool vault = action == "vault";
	in.require((action == "monitor" && resource == "node:" + audience) || (std::regex_match(action, operation) && is(service)) ||
	           (action == "hq-config" && resource == "service:concordia") || ((action == "ai-spawn" || action == "ai-inject") && is(thread)) || (vault && is(service)) ||
	           (action == "bundle" && is(repository)));
	Json out{{"subject", subject}, {"audience", audience}, {"action", action}, {"resource", resource}};
	const auto* keys = cmd::field(input, "keys");
	in.require(vault == (keys != nullptr));
	if (keys == nullptr) return out;
	in.require(keys->is_array() && !keys->empty() && keys->size() <= 500);
	static const std::regex name("[A-Za-z_][A-Za-z0-9_]*");
	std::set<std::string> sorted;
	for (const auto& key : *keys) {
		const auto text = in.text(key, 1, 128);
		in.require(std::regex_match(text, name));
		sorted.insert(text);
	}
	out["keys"] = sorted;
	return out;
}

Json claims(const Snapshot& s, std::int64_t now) {
	const auto& [subject, target, key, target_key, grant, token] = s;
	if (subject.revoked || target.revoked || key.revoked || target_key.revoked || grant.revoked || token.revoked) return nullptr;
	if (token.issued_at > now || token.expires_at <= now || token.expires_at <= token.issued_at || token.expires_at - token.issued_at > token_ttl_ms) return nullptr;
	if (token.subject != subject.id || token.audience != target.id || token.key_id != key.id || key.subject != subject.id || target_key.subject != target.id ||
	    token.grant_id != grant.id || grant.subject != subject.id || grant.audience != target.id) {
		return nullptr;
	}
	Json granted{{"action", grant.action}, {"resource", grant.resource}};
	if (grant.action == "vault") {
		if (!grant.keys.is_array() || grant.keys.empty()) return nullptr;
		granted["keys"] = grant.keys;
	}
	return Json{{"kind", "workload"},
	            {"sub", subject.id},
	            {"aud", target.id},
	            {"iat", core::to_iso8601(token.issued_at)},
	            {"exp", core::to_iso8601(token.expires_at)},
	            {"jti", token.id},
	            {"cnf", Json{{"public_key", key.public_key_pem}}},
	            {"grants", Json::array({std::move(granted)})}};
}

Json issue(io::Database& db, const Json& input, std::int64_t now) {
	const Input in(input, bad_request, {"client_id", "client_secret", "audience", "action", "resource"});
	const auto client = in.uuid("client_id"), secret = in.text("client_secret", 32, 72), audience = in.id("audience"), action = in.text("action", 1, 128),
	           resource = in.text("resource", 1, 256);
	const auto caller = authenticate(db, client, secret);
	const AppError unavailable(403, "Workload grant unavailable");
	const auto rows = db.query(snapshot_columns + " FROM workload_grants x" + snapshot_joins + "JOIN workload_keys k ON k.subject = s.id JOIN workload_grants g ON g.id = x.id "
	                               "WHERE x.subject = $1 AND x.audience = $2 AND x.action = $3 AND x.resource = $4 AND x.revoked_at IS NULL LIMIT 1",
	                           {caller.id, audience, action, resource});
	if (rows.empty()) throw unavailable;
	auto state = read_snapshot(rows.rows[0]);
	state.token = {random_uuid(), caller.id, audience, state.key.id, state.grant.id, now, now + token_ttl_ms, false};
	if (state.subject.client_id != caller.client_id || claims(state, now).is_null()) throw unavailable;
	const auto access_token = "wk1." + lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32));
	db.query("INSERT INTO workload_tokens (id, token_hash, subject, audience, key_id, grant_id, issued_at, expires_at) VALUES ($1, $2, $3, $4, $5, $6, $7, $8)",
	         {state.token.id, hash_refresh_token(access_token), caller.id, audience, state.key.id, state.grant.id, core::to_iso8601(state.token.issued_at),
	          core::to_iso8601(state.token.expires_at)});
	return Json{{"access_token", access_token}};
}

Json introspect(io::Database& db, const Json& input, std::int64_t now) {
	const Input in(input, bad_request, {"client_id", "client_secret", "audience", "token"});
	const auto client = in.uuid("client_id"), secret = in.text("client_secret", 32, 72), audience = in.id("audience"), token = in.text("token", 1, 8192);
	const auto receiver = authenticate(db, client, secret);
	if (receiver.id != audience) throw AppError(401, "Invalid workload credentials");
	const Json inactive{{"active", false}};
	const auto secret_part = std::string_view(token).substr(std::min<std::size_t>(4, token.size()));
	if (!token.starts_with("wk1.") || secret_part.size() != 43 ||
	    !std::all_of(secret_part.begin(), secret_part.end(), [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '-'; })) {
		return inactive;
	}
	const auto rows = db.query(snapshot_columns + ", x.id, x.subject, x.audience, x.key_id, x.grant_id, " + cmd::iso("x.issued_at") + ", " + cmd::iso("x.expires_at") +
	                               ", x.revoked_at IS NOT NULL FROM workload_tokens x" + snapshot_joins +
	                               "JOIN workload_keys k ON k.id = x.key_id JOIN workload_grants g ON g.id = x.grant_id WHERE x.token_hash = $1 LIMIT 1",
	                           {hash_refresh_token(token)});
	if (rows.empty()) return inactive;
	const auto& r = rows.rows[0];
	auto state = read_snapshot(r);
	state.token = {*r[20], *r[21], *r[22], *r[23], *r[24], core::parse_iso8601(*r[25]).value(), core::parse_iso8601(*r[26]).value(), r[27] == "t"};
	if (state.target.id != receiver.id || state.target.client_id != receiver.client_id) return inactive;
	auto found = claims(state, now);
	return found.is_null() ? inactive : Json{{"active", true}, {"claims", std::move(found)}};
}

// ── 入口 ────────────────────────────────────────────────────

namespace {

front::Response reply(const Config& config, int status, const Json& body) {
	auto res = front::json_response(config, status, body);
	res.headers.emplace_back("Cache-Control", "no-store");
	res.headers.emplace_back("Pragma", "no-cache");
	return res;
}

} // namespace

bool is_route(const front::Request& request) {
	return request.method == "POST" && (request.path == "/api/workload/token" || request.path == "/api/workload/introspect");
}

front::Response refuse_plain(const Config& config) { return reply(config, 403, Json{{"error", "Workload endpoints require TLS"}}); }

front::Response handle(io::Database& db, SessionStore& sessions, const Config& config, const front::Request& request) {
	if (!is_route(request)) return reply(config, 404, Json{{"error", "Not found"}});
	const auto type = front::header_or_empty(request, "content-type");
	if (lapilli::text::ascii_lower(lapilli::text::js_trim(type.substr(0, type.find(';')))) != "application/json") return reply(config, 400, Json{{"error", "JSON is required"}});
	const bool token = request.path.ends_with("/token");
	try {
		sessions.check_rate_limit(std::string("workload:") + (token ? "token" : "introspect") + ":" + core::rate_limit_subject(front::client_ip(config, request)), 120, 60);
		const auto input = lapilli::json::try_parse(request.body);
		if (!input) throw AppError(400, bad_request);
		return reply(config, 200, token ? issue(db, *input, core::now_ms()) : introspect(db, *input, core::now_ms()));
	} catch (const AppError& error) {
		const auto failure = classify_error(error, config.is_development);
		return reply(config, failure.status, Json{{"error", failure.message}});
	} catch (const std::exception&) {
		// DB や暗号の例外の文言には、資格情報や SQL の値が混ざり得るので出さない。
		core::log::error("[workload] request failed");
		return reply(config, 503, Json{{"error", "Workload authority unavailable"}});
	}
}

// ── 管理 ────────────────────────────────────────────────────

void register_commands(Dispatcher& d) {
	d.declare_module("workload_authority", "Unknown workload management action", false);
	const auto admin = [&d](const std::string& action, CommandHandler handler) {
		d.add("workload_authority", action, [action, handler = std::move(handler)](CommandContext& ctx, const Json& p) {
			if (!is_effective_admin(ctx.db, ctx.user_id)) throw AppError(403, "System admin required");
			try {
				return handler(ctx, p);
			} catch (const AppError&) {
				throw;
			} catch (const std::exception&) {
				core::log::error("[workload] " + action + " failed");
				throw AppError(503, "Workload management unavailable");
			}
		});
	};
	admin("register", [](CommandContext& ctx, const Json& p) {
		const auto data = parse_registration(p);
		const auto id = data.at("id").get<std::string>(), client = random_uuid(), key = random_uuid();
		const auto secret = lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32));
		const auto digest = core::bcrypt::hash(secret, 12);
		ctx.db.transaction([&](io::Database& tx) {
			tx.query("INSERT INTO workload_principals (id, client_id, client_secret_hash) VALUES ($1, $2, $3)", {id, client, digest});
			tx.query("INSERT INTO workload_keys (id, subject, public_key_pem) VALUES ($1, $2, $3)", {key, id, data.at("publicKeyPem").get<std::string>()});
		});
		return Json{{"id", id}, {"key_id", key}, {"client_id", client}, {"client_secret", secret}};
	});
	admin("grant", [](CommandContext& ctx, const Json& p) {
		const auto data = parse_grant(p);
		const auto id = random_uuid();
		const auto text = [&data](const char* key) { return data.at(key).get<std::string>(); };
		ctx.db.query("INSERT INTO workload_grants (id, subject, audience, action, resource, keys) VALUES ($1, $2, $3, $4, $5, $6::jsonb)",
		             {id, text("subject"), text("audience"), text("action"), text("resource"),
		              data.contains("keys") ? io::PgValue(lapilli::json::stringify(data.at("keys"))) : io::PgValue()});
		return Json{{"id", id}};
	});
	for (const auto& [action, table] : {std::pair{"revoke_principal", "workload_principals"}, {"revoke_key", "workload_keys"}, {"revoke_grant", "workload_grants"},
	                                    {"revoke_token", "workload_tokens"}}) {
		admin(action, [table = std::string(table)](CommandContext& ctx, const Json& p) {
			const Input in(p, "Invalid revocation request", {"id"});
			const auto id = table == "workload_principals" ? in.id("id") : in.uuid("id");
			ctx.db.query("UPDATE " + table + " SET revoked_at = coalesce(revoked_at, CURRENT_TIMESTAMP) WHERE id = $1", {id});
			return Json{{"revoked", true}};
		});
	}
}

} // namespace cr::app::workload

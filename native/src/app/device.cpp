// Domain: authentication
// @implements SPEC-DEVICE-SESSION
// @implements SPEC-DEVICE-ROTATION
#include "app/device.hpp"
#include "app/command_util.hpp"
#include "core/client_ip.hpp"
#include "core/integer.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include <algorithm>

namespace cr::app::browser_device {
namespace {
using namespace lapilli::crypto;
struct Cookie {
	bool dev;
	std::string name;
	Cookie(const Config &config, const AuthRequestCtx &ctx)
	    : dev(config.is_development &&
	          (ctx.hostname == "localhost" || ctx.hostname == "127.0.0.1" || ctx.hostname == "[::1]")),
	      name(dev ? "cernere-device-dev" : "__Host-cernere-device") {}
	std::string build(const std::string &token = {}, std::int64_t seconds = 0) const {
		auto result = name + "=" + token + "; Path=/; " + (dev ? "" : "Secure; ") + "HttpOnly; SameSite=Strict";
		if (!dev || token.empty())
			result += "; Max-Age=" + std::to_string(std::max<std::int64_t>(0, seconds));
		return result;
	}
	std::string read(std::string_view header) const {
		while (!header.empty()) {
			auto pos = header.find(';');
			auto item = lapilli::text::js_trim(header.substr(0, pos));
			if (item.starts_with(name + "="))
				return item.substr(name.size() + 1);
			if (pos == header.npos)
				break;
			header.remove_prefix(pos + 1);
		}
		return {};
	}
};
void check_origin(const Config &config, const AuthRequestCtx &ctx) {
	if (ctx.origin.empty())
		throw AppError(403, "Origin header is required");
	for (auto origin : config.webauthn_origins) {
		origin = lapilli::text::js_trim(origin);
		while (origin.ends_with('/'))
			origin.pop_back();
		if (origin == ctx.origin)
			return;
	}
	throw AppError(403, "Origin is not allowed");
}
std::string next_secret(const Config::DeviceKeys &keys, const std::string &id, std::uint64_t generation,
                        const std::string &rotation) {
	auto input = "next" + id;
	for (int shift = 56; shift >= 0; shift -= 8)
		input.push_back(static_cast<char>((generation >> shift) & 255));
	return base64url_encode(hmac_sha256(keys.rotate, input + rotation));
}
std::string hash(const Config::DeviceKeys &keys, const std::string &id, const std::string &secret) {
	return hmac_sha256_hex(keys.verify, "cdt1" + id + secret);
}
HttpReply session(AuthDeps &d, const AuthRequestCtx &ctx, bool logout) {
	check_origin(d.config, ctx);
	Cookie cookie(d.config, ctx);
	HttpReply result{200, Json{{"ok", true}}, {cookie.build()}, {}};
	if (!d.config.device_sessions_enabled || !d.config.device_keys) {
		if (logout)
			return result;
		throw AppError(503, "Device sessions are not enabled");
	}
	if (!logout) {
		d.sessions.check_rate_limit("device-session:" + core::rate_limit_subject(ctx.ip), 60, 60);
		if (ctx.rotation_id.empty())
			throw AppError(400, "X-Cernere-Rotation-Id header is required");
		if (!is_uuid(ctx.rotation_id))
			throw AppError(400, "X-Cernere-Rotation-Id must be a UUID");
	}
	const auto token = cookie.read(ctx.cookie_header);
	if (token.size() < 43 || !token.starts_with("cdt1.") || token[41] != '.' || !is_uuid(token.substr(5, 36))) {
		if (logout)
			return result;
		return {401, Json{{"error", "Device credential is missing"}, {"code", "DEVICE_CREDENTIAL_MISSING"}}, {}, {}};
	}
	const auto id = token.substr(5, 36);
	auto secret = token.substr(42);
	const auto &keys = *d.config.device_keys;
	const auto reject = [&](std::string code,
	                        std::string message = "Device credential requires passkey re-authentication") {
		if (!logout)
			result = {401, Json{{"error", message}, {"code", code}}, {cookie.build()}, {}};
	};
	d.db.transaction([&](io::Database &tx) {
		// Same lock order as recovery and revoke-all. Recheck the owner under lock.
		const auto user = tx.query("SELECT id,role,mfa_revision,auth_epoch FROM users WHERE id=(SELECT user_id FROM "
		                           "device_credentials WHERE id=$1) FOR UPDATE",
		                           {id});
		if (user.empty())
			return reject("DEVICE_CREDENTIAL_INVALID", "Device credential is invalid");
		const auto &u = user.rows.front();
		const auto rows = tx.query(
		    "SELECT d.id,d.authentication,d.auth_epoch,d.token_key_id,d.revoked_at,d.expires_at<=now(),"
		    "d.current_secret_hash,d.previous_secret_hash,d.previous_valid_until>now(),d.last_rotation_id,"
		    "d.last_rotated_at>now()-interval '30 seconds',d.generation," +
		        cmd::iso("d.expires_at") +
		        ","
		        "floor(extract(epoch FROM d.expires_at-now()))::bigint,"
		        "EXISTS(SELECT 1 FROM passkeys p WHERE p.id=d.root_passkey_id AND p.user_id=d.user_id AND p.revoked_at "
		        "IS NULL) "
		        "FROM device_credentials d WHERE d.id=$1 AND d.user_id=$2 AND d.client_kind='browser' "
		        "AND d.proof_public_key IS NULL AND d.proof_project IS NULL AND d.proof_ip_tag IS NULL FOR UPDATE",
		    {id, u[0]});
		if (rows.empty())
			return reject("DEVICE_CREDENTIAL_INVALID", "Device credential is invalid");
		const auto &row = rows.rows.front();
		auto auth = cmd::parse_jsonb(row[1]);
		if (row[14] != "t" || row[2] != u[3] || row[3] != keys.id || !core::jwt::is_authentication_evidence(auth) ||
		    auth.at("revision") != core::require_integer<std::int64_t>(*u[2]))
			return reject("PASSKEY_REQUIRED", "Device authentication changed");
		if (row[4])
			return reject("DEVICE_CREDENTIAL_REVOKED");
		if (row[5] == "t")
			return reject("DEVICE_CREDENTIAL_EXPIRED");
		const auto &device = *row[0];
		const auto presented = hash(keys, device, secret);
		bool current = constant_time_equal(presented, *row[6]);
		if (!current && !(row[8] == "t" && row[7] && constant_time_equal(presented, *row[7])))
			return reject("PASSKEY_REQUIRED");
		if (logout) {
			tx.query("UPDATE device_credentials SET revoked_at=now(),revoked_reason='logout' WHERE id=$1", {device});
			return;
		}
		const auto generation = core::require_integer<std::uint64_t>(*row[11]);
		if (!current) {
			if (row[9] != ctx.rotation_id) {
				result = {
				    409,
				    Json{{"code", "DEVICE_ROTATION_CONFLICT"}, {"error", "Device credential rotation is in flight"}},
				    {},
				    {}};
				return;
			}
			secret = next_secret(keys, device, generation, ctx.rotation_id);
			if (!constant_time_equal(hash(keys, device, secret), *row[6]))
				return reject("PASSKEY_REQUIRED");
		} else if (row[10] != "t") {
			secret = next_secret(keys, device, generation + 1, ctx.rotation_id);
			tx.query("UPDATE device_credentials SET generation=generation+1,previous_secret_hash=current_secret_hash,"
			         "previous_valid_until=now()+interval '30 seconds',last_rotation_id=$2,last_rotated_at=now(),"
			         "current_secret_hash=$3 WHERE id=$1",
			         {device, ctx.rotation_id, hash(keys, device, secret)});
		}
		tx.query("UPDATE device_credentials SET last_used_at=now() WHERE id=$1", {device});
		const auto access = generate_access_token(tx, d.config, *u[0], *u[1], auth, core::require_integer<std::int64_t>(*u[3]), device);
		result = {200,
		          Json{{"accessToken", access}, {"deviceId", device}, {"expiresAt", *row[12]}},
		          {cookie.build("cdt1." + device + "." + secret, core::require_integer<std::int64_t>(*row[13]))},
		          {}};
	});
	return result;
}
} // namespace
TokenPair issue(io::Database &tx, const Config &config, const AuthRequestCtx &ctx, const std::string &user,
                const std::string &passkey, const Json &authentication, std::int64_t epoch,
                std::vector<std::string> &cookies) {
	if (ctx.hostname.empty())
		throw AppError(403, "Browser device context required");
	check_origin(config, ctx);
	const auto &keys = config.device_keys.value();
	const auto id = random_uuid(), secret = base64url_encode(random_bytes(32));
	tx.query("INSERT INTO "
	         "device_credentials(id,user_id,root_passkey_id,client_kind,token_key_id,authentication,auth_epoch,"
	         "generation,current_secret_hash,expires_at) "
	         "VALUES($1,$2,$3,'browser',$4,$5::jsonb,$6,0,$7,now()+interval '30 days')",
	         {id, user, passkey, keys.id, authentication.dump(), std::to_string(epoch), hash(keys, id, secret)});
	const auto role = current_user_state(tx, user).role;
	auto access = generate_access_token(tx, config, user, role, authentication, epoch, id);
	cookies.push_back(Cookie(config, ctx).build("cdt1." + id + "." + secret, 30 * 86400));
	return {access, "", epoch, role};
}
Json list(io::Database &db, const std::string &user) {
	const auto rows = db.query("SELECT id::text AS id, client_kind, " + cmd::iso("created_at") + " AS created_at, " +
	                               cmd::iso("last_used_at") + " AS last_used_at, " + cmd::iso("expires_at") +
	                               " AS expires_at FROM device_credentials "
	                               "WHERE user_id = $1 AND revoked_at IS NULL AND expires_at > now()",
	                           {user});
	Json devices = Json::array();
	for (std::size_t i = 0; i < rows.size(); ++i) {
		devices.push_back(Json{{"deviceId", rows.at(i, "id").value_or("")},
		                       {"clientKind", rows.at(i, "client_kind").value_or("")},
		                       {"createdAt", rows.at(i, "created_at").value_or("")},
		                       {"lastUsedAt", rows.at(i, "last_used_at").value_or("")},
		                       {"expiresAt", rows.at(i, "expires_at").value_or("")}});
	}
	return devices;
}
HttpReply route(AuthDeps &d, const std::string &action, const std::string &header, const AuthRequestCtx &ctx) {
	if (action == "session" || action == "logout")
		return session(d, ctx, action == "logout");
	if (action == "revoke" || action == "revoke-all")
		throw AppError(403, "Use an authenticated device_session WebSocket command");
	if (action == "list") {
		auto token = core::jwt::extract_bearer(header);
		if (!token)
			throw AppError(401, "Unauthorized: missing bearer token");
		try {
			auto claims = verify_user_token(d.db, d.config, *token, core::now_ms() / 1000);
			return {200, Json{{"devices", list(d.db, claims.at("sub").get<std::string>())}}, {}, {}};
		} catch (const Revoked &) {
			throw AppError(401, "Unauthorized: invalid token");
		}
	}
	throw AppError(404, "Unknown device action: " + action);
}
} // namespace cr::app::browser_device

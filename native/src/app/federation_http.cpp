// Domain: account-federation
// @spec 2 台目の端末のログインとアカウント連携 (フェデレーション) 設計 / 4. 2 台目の端末のログイン (引き継ぎメニュー)
// http/federation-handler.ts and federation/{store,join-request,policy}.ts
#include "app/federation_http.hpp"
#include "app/command_util.hpp"
#include "app/federation.hpp"
#include "app/input_uuid.hpp"
#include "app/mfa.hpp"
#include "app/pairing.hpp"
#include "app/passkey.hpp"
#include "app/project_dispatch.hpp"
#include "app/security_event.hpp"
#include "core/client_ip.hpp"
#include "core/integer.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"
#include <algorithm>

namespace cr::app {
namespace {
using namespace lapilli::crypto;
std::string text(const Json &p, const char *key) {
	auto it = p.find(key);
	return it != p.end() && it->is_string() ? it->get<std::string>() : "";
}
void check(bool ok, const char *message) {
	if (!ok)
		throw AppError(400, message);
}
struct Actor {
	std::string id, token;
	Json claims;
};
Actor authenticate(AuthDeps &d, const std::string &header, bool optional = false) {
	if (optional && lapilli::text::js_trim(header).empty())
		return {};
	auto token = core::jwt::extract_bearer(header);
	if (!token)
		throw AppError(401, "Unauthorized: missing bearer token");
	auto claims = verify_user_token(d.db, d.config, *token, core::now_ms() / 1000);
	return {text(claims, "sub"), *token, claims};
}
void prove(AuthDeps &d, const AuthRequestCtx &ctx, const Actor &a, const std::string &action,
           const std::string &resource) {
	consume_action_proof(d.sessions.redis(), ctx.action_proof,
	                     {a.id, http_action_binding(a.token), "federation." + action, resource});
}
Json describe(io::Database &db, const std::string &user) {
	auto rows = db.query(
	    "SELECT f.id,f.subject_id,f.primary_user_id,f.revision,m.user_id,u.display_name,m.joined_via," +
	        cmd::iso("m.joined_at") +
	        ", (SELECT count(*) FROM passkeys WHERE user_id=m.user_id AND revoked_at IS NULL) FROM "
	        "account_federation_members a "
	        "JOIN account_federations f ON f.id=a.federation_id JOIN account_federation_members m ON "
	        "m.federation_id=f.id JOIN users u ON u.id=m.user_id WHERE a.user_id=$1 ORDER BY m.joined_at,m.user_id",
	    {user});
	Json out = {{"federationId", nullptr},
	            {"subjectId", user},
	            {"primaryUserId", user},
	            {"revision", 0},
	            {"members", Json::array()}};
	if (rows.empty())
		return out;
	auto &f = rows.rows.front();
	out["federationId"] = *f[0];
	out["subjectId"] = *f[1];
	out["primaryUserId"] = *f[2];
	out["revision"] = core::require_integer<std::int64_t>(*f[3]);
	for (auto &r : rows.rows)
		out["members"].push_back(Json{{"userId", *r[4]},
		                              {"displayName", cmd::nullable(r[5])},
		                              {"joinedVia", *r[6]},
		                              {"joinedAt", *r[7]},
		                              {"isPrimary", r[4] == r[2]},
		                              {"isSelf", r[4] == user},
		                              {"isFounder", r[4] == r[1]},
		                              {"passkeyCount", core::require_integer<std::int64_t>(*r[8])}});
	return out;
}
Json usage(io::Database &db, const std::string &user) {
	auto subject = resolve_service_subject(db, user).subject;
	auto projects = db.query("SELECT key,name,storage_slug,schema_definition->'user_data'->'columns',is_active,EXISTS "
	                         "(SELECT 1 FROM user_service_consents c WHERE c.user_id=$1 AND c.subject_kind='project' "
	                         "AND c.subject_key=p.key) FROM managed_projects p",
	                         {subject});
	Json result = Json::array();
	for (auto &row : projects.rows) {
		bool used = row[5] == "t";
		if (!used && row[4] == "t" && row[3]) {
			auto cols = cmd::parse_jsonb(row[3]);
			if (!cols.is_object() || cols.empty())
				continue;
			auto table = project_table(*row[2]);
			if (db.query("SELECT 1 WHERE to_regclass($1) IS NOT NULL", {table}).empty())
				continue;
			auto data = db.query("SELECT to_jsonb(p) FROM " + table + " p WHERE user_id=$1", {subject});
			if (data.empty())
				continue;
			auto record = cmd::parse_jsonb(data.rows.front()[0]);
			for (auto &[name, col] : cols.items()) {
				if (col.contains("_deleted") && col.at("_deleted") == true)
					continue;
				if (record.contains(name) && !record.at(name).is_null() && record.at(name) != "")
					used = true;
			}
		}
		if (used)
			result.push_back(Json{{"kind", "project"}, {"key", *row[0]}, {"name", *row[1]}});
	}
	auto clients = db.query("SELECT client_id,name FROM oidc_clients o JOIN user_service_consents c ON "
	                        "c.subject_kind='oidc_client' AND c.subject_key=o.client_id WHERE c.user_id=$1",
	                        {subject});
	for (auto &r : clients.rows)
		result.push_back(Json{{"kind", "oidc_client"}, {"key", *r[0]}, {"name", *r[1]}});
	std::stable_sort(result.begin(), result.end(),
	                 [](const Json &a, const Json &b) { return a.at("name") < b.at("name"); });
	return result;
}
void audit(io::Database &db, const std::string &id, const std::string &action, const std::string &actor,
           const std::string &target) {
	db.query("INSERT INTO account_federation_events(id,federation_id,action,actor_user_id,target_user_id) "
	         "VALUES($1,$2,$3,$4,$5)",
	         {random_uuid(), id, action, actor, target});
}
[[noreturn]] void conflict() {
	throw AppError(409, "The federation changed; reload and try again", "federation_revision_conflict");
}
std::vector<std::string> members(io::Database &tx, const std::string &id) {
	auto rows = tx.query(
	    "SELECT user_id FROM account_federation_members WHERE federation_id=$1 ORDER BY joined_at,user_id", {id});
	std::vector<std::string> out;
	for (auto &r : rows.rows)
		out.push_back(*r[0]);
	return out;
}
Json change(AuthDeps &d, const Actor &actor, const AuthRequestCtx &ctx, const Json &p, bool primary) {
	auto target = text(p, "userId");
	check(p.size() == 2 && is_input_uuid(target) && p.contains("expectedRevision") &&
	          core::jwt::is_js_safe_integer(p.at("expectedRevision")) && p.at("expectedRevision") >= 0,
	      "userId and expectedRevision are required");
	auto membership = resolve_service_subject(d.db, actor.id);
	if (!membership.federation_id)
		throw AppError(404, "This account is not federated");
	auto id = *membership.federation_id;
	prove(d, ctx, actor, primary ? "set_primary" : "remove", primary ? id : id + ":" + target);
	d.db.transaction([&](io::Database &tx) {
		auto row = tx.query("SELECT primary_user_id,revision FROM account_federations WHERE id=$1 FOR UPDATE", {id});
		if (row.empty())
			conflict();
		assert_user_session_current(tx, d.config, actor.claims);
		auto &r = row.rows.front();
		auto ids = members(tx, id);
		auto has = [&](const std::string &v) { return std::find(ids.begin(), ids.end(), v) != ids.end(); };
		if (primary && r[0] != actor.id)
			throw AppError(403, "Only the current primary account can choose the primary", "federation_not_primary");
		if (!has(target) || !has(actor.id))
			throw AppError(400, "The account is not part of this federation", "federation_not_member");
		if (!primary && target != actor.id && r[0] != actor.id)
			throw AppError(403, "Only the primary account can remove another account", "federation_not_allowed");
		if (p.at("expectedRevision") != core::require_integer<std::int64_t>(*r[1]))
			conflict();
		if (primary) {
			if (target == r[0])
				throw AppError(400, "That account is already the primary", "federation_unchanged");
			tx.query("UPDATE account_federations SET primary_user_id=$2,revision=revision+1 WHERE id=$1", {id, target});
			audit(tx, id, "set_primary", actor.id, target);
		} else {
			audit(tx, id, target == actor.id ? "leave" : "remove", actor.id, target);
			if (ids.size() <= 2) {
				tx.query("DELETE FROM account_federation_members WHERE federation_id=$1", {id});
				tx.query("DELETE FROM account_federations WHERE id=$1", {id});
			} else {
				tx.query("DELETE FROM account_federation_members WHERE federation_id=$1 AND user_id=$2", {id, target});
				auto next = target == r[0] ? (ids.front() == target ? ids[1] : ids.front()) : *r[0];
				tx.query("UPDATE account_federations SET revision=revision+1,primary_user_id=$2 WHERE id=$1",
				         {id, next});
			}
		}
		for (auto &u : ids)
			record_security_event(tx, u, primary ? "federation.primary_changed" : "federation.left", Json::object());
	});
	return describe(d.db, actor.id);
}
Json approval_state(io::Database &db, const std::string &id) {
	auto principal = current_user_state(db, id);
	auto subject = require_service_access(db, id);
	auto rows = db.query("SELECT revision FROM account_federations WHERE id=$1", {subject.federation_id});
	return Json{{"epoch", principal.auth_epoch},
	            {"mfaRevision", principal.mfa_revision},
	            {"role", principal.role},
	            {"primary", subject.primary_user_id},
	            {"federation", cmd::nullable(subject.federation_id)},
	            {"revision", rows.empty() ? Json(nullptr) : Json(*rows.rows.front()[0])}};
}
void join_locked(AuthDeps &d, io::Database &tx, const Actor &a, const Json &request, bool fresh) {
	auto approver = text(request, "approverUserId");
	auto denied = [](const char *message) { throw AppError(409, message, "federation_join_refused"); };
	if (a.id == approver)
		denied("An account cannot federate with itself");
	if (tx.query("SELECT id FROM users WHERE id IN ($1,$2) ORDER BY id FOR UPDATE", {a.id, approver}).size() != 2)
		conflict();
	if (!fresh)
		assert_user_session_current(tx, d.config, a.claims);
	auto lock = tx.query("SELECT f.id FROM account_federations f JOIN account_federation_members m ON "
	                     "m.federation_id=f.id WHERE m.user_id=$1 FOR UPDATE OF f",
	                     {approver});
	auto joiner = resolve_service_subject(tx, a.id);
	if (joiner.federation_id)
		denied("This account is already federated with other accounts");
	if (joiner.detached_founder)
		denied("This account's number is still used by a federation it left");
	std::string id;
	if (lock.empty()) {
		if (resolve_service_subject(tx, approver).detached_founder)
			denied("This account's number is still used by a federation it left");
		id = random_uuid();
		tx.query("INSERT INTO account_federations(id,subject_id,primary_user_id,revision) VALUES($1,$2,$2,0)",
		         {id, approver});
		tx.query("INSERT INTO account_federation_members(federation_id,user_id,joined_via) VALUES($1,$2,'founder')",
		         {id, approver});
		audit(tx, id, "create", approver, approver);
	} else
		id = *lock.rows.front()[0];
	auto ids = members(tx, id);
	if (std::find(ids.begin(), ids.end(), approver) == ids.end())
		conflict();
	if (ids.size() >= 10)
		denied("A federation can hold up to 10 accounts");
	tx.query("INSERT INTO account_federation_members(federation_id,user_id,joined_via) "
	         "VALUES($1,$2,$3)",
	         {id, a.id, fresh ? "qr_new_device" : "qr_existing_account"});
	tx.query("UPDATE account_federations SET revision=revision+1 WHERE id=$1", {id});
	audit(tx, id, "join", approver, a.id);
	ids.push_back(a.id);
	Json detail = Json::object();
	if (!text(request, "device").empty())
		detail["device"] = request.at("device");
	for (auto &u : ids)
		record_security_event(tx, u, "federation.joined", detail);
}
void join(AuthDeps &d, const Actor &a, const Json &request) {
	d.db.transaction([&](io::Database &tx) { join_locked(d, tx, a, request, false); });
}
[[noreturn]] void expired() {
	throw AppError(410, "This sign-in transfer has expired. Start again.", "federation_join_expired");
}
std::string digest(const std::string &v) { return base64url_encode(sha256_raw(v)); }
std::string secret() { return base64url_encode(random_bytes(32)); }
std::string token_key(const std::string &token) { return "federation:join:tok:" + digest(token); }
std::string request_key(const std::string &id) { return "federation:join:req:" + id; }
struct Request {
	std::string raw;
	Json data;
	std::int64_t remaining() const {
		auto ms = data.at("expiresAt").get<std::int64_t>() - core::now_ms();
		if (ms <= 0)
			expired();
		return ms;
	}
	void save(io::Redis &redis) {
		auto next = data.dump();
		if (redis
		        .eval("if redis.call('GET',KEYS[1])~=ARGV[1] then return 0 "
		              "end;redis.call('SET',KEYS[1],ARGV[2],'KEEPTTL');return 1",
		              {request_key(text(data, "id"))}, {raw, next})
		        .integer != 1)
			expired();
		raw = next;
	}
};
Request load(io::Redis &redis, const std::string &id) {
	if (!is_input_uuid(id))
		expired();
	auto raw = redis.get(request_key(id));
	if (!raw)
		expired();
	auto v = lapilli::json::try_parse(*raw);
	if (!v || text(*v, "id") != id || !v->contains("expiresAt") || !core::jwt::is_js_safe_integer(v->at("expiresAt")))
		expired();
	Request req{*raw, *v};
	req.remaining();
	return req;
}
Json view(io::Database &db, const Request &req) {
	auto &v = req.data;
	Json services = Json::array();
	if (text(v, "kind") == "existing_account" && is_uuid(text(v, "joinerUserId")))
		services = usage(db, text(v, "joinerUserId"));
	return Json{{"requestId", v.at("id")},    {"state", v.at("state")},
	            {"kind", v.at("kind")},       {"device", v.at("device")},
	            {"joinerUserId", nullptr},    {"expiresIn", (req.remaining() + 999) / 1000},
	            {"joinerServices", services}, {"approvalResource", v.at("id")}};
}
std::string attach_device(Json &v, const Actor &a, const AuthRequestCtx &ctx) {
	auto key = secret();
	v["kind"] = a.id.empty() ? "new_device" : "existing_account";
	if (!a.id.empty())
		v["joinerUserId"] = a.id;
	v["deviceSecretDigest"] = digest(key);
	v["code"] = verification_code().substr(0, 4);
	v["device"] = pairing::device_label(ctx.user_agent);
	return key;
}
Json create(AuthDeps &d, const Actor &a, const AuthRequestCtx &ctx, bool invite) {
	auto id = random_uuid(), token = secret();
	Json v = {{"id", id},
	          {"kind", nullptr},
	          {"initiator", invite ? "approver" : "device"},
	          {"state", "open"},
	          {"approverUserId", nullptr},
	          {"joinerUserId", nullptr},
	          {"deviceSecretDigest", nullptr},
	          {"code", nullptr},
	          {"device", nullptr},
	          {"codeAttempts", 0},
	          {"expiresAt", core::now_ms() + 600000}};
	auto base = lapilli::url::parse(d.config.frontend_url);
	if (!base)
		throw AppError(503, "Sign-in transfer unavailable");
	Json out = {{"requestId", id}, {"expiresIn", 600}};
	if (invite) {
		v["approverUserId"] = a.id;
		out["joinUrl"] = base->origin() + "/federate/join#t=" + token;
	} else {
		out["deviceSecret"] = attach_device(v, a, ctx);
		out["code"] = v.at("code");
		out["approveUrl"] = base->origin() + "/federate/approve#t=" + token;
	}
	d.sessions.redis().eval(
	    "redis.call('SET',KEYS[1],ARGV[1],'PX',600000);redis.call('SET',KEYS[2],ARGV[2],'PX',600000);return 1",
	    {request_key(id), token_key(token)}, {v.dump(), id});
	return out;
}
bool valid_secret(const std::string &v) {
	auto n = lapilli::text::to_utf16(v).size();
	return n >= 16 && n <= 512;
}
Json transfer(AuthDeps &d, const AuthRequestCtx &ctx, const std::string &op, const Json &p, const std::string &header) {
	auto &redis = d.sessions.redis();
	auto ip = core::rate_limit_subject(ctx.ip);
	if (op == "request-create") {
		d.sessions.check_rate_limit("federation-request:" + ip, 10, 600);
		d.sessions.check_rate_limit("federation-request:wide:" + core::wide_rate_limit_subject(ctx.ip), 600, 600);
		d.sessions.check_rate_limit("federation-request:global", 6000, 600);
		return create(d, authenticate(d, header, true), ctx, false);
	}
	if (op == "invite-create") {
		auto a = authenticate(d, header);
		d.sessions.check_rate_limit("federation-invite:" + a.id, 10, 600);
		return create(d, a, ctx, true);
	}
	if (op == "invite-claim" || op == "request-claim") {
		bool device = op == "invite-claim";
		Actor a;
		if (!device)
			a = authenticate(d, header);
		d.sessions.check_rate_limit("federation-claim:" + (device ? ip : a.id), 30, 600);
		auto token = text(p, "token");
		check(p.size() == 1 && valid_secret(token), "token is required");
		if (device)
			a = authenticate(d, header, true);
		auto id = redis.getdel(token_key(token));
		if (!id)
			expired();
		auto req = load(redis, *id);
		auto &v = req.data;
		if (text(v, "state") != "open" || text(v, "initiator") != (device ? "approver" : "device"))
			expired();
		v["state"] = "claimed";
		if (device) {
			check(a.id.empty() || a.id != text(v, "approverUserId"), "Scan this code on the device you want to add");
			auto key = attach_device(v, a, ctx);
			req.save(redis);
			return Json{{"requestId", *id},
			            {"code", v.at("code")},
			            {"deviceSecret", key},
			            {"kind", v.at("kind")},
			            {"expiresIn", (req.remaining() + 999) / 1000}};
		}
		check(a.id != text(v, "joinerUserId"), "Scan this code on another account's device");
		v["approverUserId"] = a.id;
		req.save(redis);
		return view(d.db, req);
	}
	auto id = text(p, "requestId");
	if (op == "request-status" || op == "join-complete") {
		bool status = op == "request-status";
		if (status)
			d.sessions.check_rate_limit("federation-status:" + ip, 600, 600);
		auto key = text(p, "deviceSecret");
		check(p.size() == 2 && is_input_uuid(id) && valid_secret(key), "requestId and deviceSecret are required");
		Actor a;
		if (!status) {
			a = authenticate(d, header);
			prove(d, ctx, a, "join", id);
		}
		auto req = load(redis, id);
		auto &v = req.data;
		if (!constant_time_equal(text(v, "deviceSecretDigest"), digest(key)))
			throw AppError(404, "Sign-in transfer not found");
		if (status)
			return Json{
			    {"state", v.at("state")}, {"kind", v.at("kind")}, {"expiresIn", (req.remaining() + 999) / 1000}};
		if (text(v, "state") != "approved" || !is_uuid(text(v, "approverUserId")))
			throw AppError(409, "This sign-in transfer is not approved yet");
		if (text(v, "joinerUserId") != a.id || text(v, "kind") != "existing_account")
			throw AppError(403, "This sign-in transfer belongs to another account");
		auto done = "federation:join:done:" + id;
		if (redis
		        .eval("if redis.call('GET',KEYS[1])~=ARGV[1] then return 0 end; if "
		              "redis.call('SET',KEYS[2],'1','PX',ARGV[2],'NX') then return 1 end;return 0",
		              {request_key(id), done}, {req.raw, std::to_string(req.remaining())})
		        .integer != 1)
			throw AppError(409, "This sign-in transfer was already used");
		try {
			join(d, a, v);
		} catch (...) {
			redis.del({done});
			throw;
		}
		v["state"] = "completed";
		// The DB commit and completion marker stand even if the request has just expired.
		redis.eval(
		    "if redis.call('GET',KEYS[1])==ARGV[1] then redis.call('SET',KEYS[1],ARGV[2],'KEEPTTL') end;return 1",
		    {request_key(id)}, {req.raw, v.dump()});
		return describe(d.db, a.id);
	}
	if (op == "request-describe" || op == "request-approve") {
		bool approval = op == "request-approve";
		auto code = text(p, "code");
		if (approval)
			check(p.size() == 2 && is_input_uuid(id) && code.size() == 4 &&
			          code.find_first_not_of("0123456789") == code.npos,
			      "requestId and the 4-digit number shown on the other device are required");
		auto a = authenticate(d, header);
		if (!approval)
			check(p.size() == 1 && is_input_uuid(id), "requestId is required");
		else {
			prove(d, ctx, a, "approve", id);
			d.sessions.check_rate_limit("federation-approve:" + id, 10, 600);
		}
		auto req = load(redis, id);
		auto &v = req.data;
		if (text(v, "approverUserId") != a.id)
			throw AppError(404, "Sign-in transfer not found");
		if (approval) {
			if (text(v, "state") != "claimed")
				throw AppError(409, "This sign-in transfer cannot be approved now");
			if (!constant_time_equal(text(v, "code"), code)) {
				auto attempts = v.at("codeAttempts").get<int>() + 1;
				v["codeAttempts"] = attempts;
				if (attempts >= 3)
					v["state"] = "locked";
				req.save(redis);
				if (attempts >= 3)
					throw AppError(409, "The number did not match too many times; start again",
					               "federation_join_code_locked");
				throw AppError(400, "The number does not match the one on the other device",
				               "federation_join_code_mismatch");
			}
			if (text(v, "kind") == "new_device") {
				v["approvalState"] = approval_state(d.db, a.id);
				assert_user_session_current(d.db, d.config, a.claims);
				if (a.claims.contains("deviceId") && !a.claims.at("deviceId").is_null()) {
					v["approvalDevice"] = Json{{"deviceId", a.claims.at("deviceId")},
					                           {"authentication", a.claims.at("authentication")}};
				}
			}
			v["state"] = "approved";
			req.save(redis);
		}
		return view(d.db, req);
	}
	if (op == "describe")
		return describe(d.db, authenticate(d, header).id);
	if (op == "my-services")
		return Json{{"services", usage(d.db, authenticate(d, header).id)}};
	if (op == "set-primary" || op == "remove")
		return change(d, authenticate(d, header), ctx, p, op == "set-primary");
	throw AppError(404, "Unknown federation action: " + op);
}
} // namespace
Json with_new_device(AuthDeps &d, const Json &input, const std::function<Json(const Json &)> &create_account) {
	auto id = text(input, "requestId"), secret_value = text(input, "deviceSecret");
	check(input.is_object() && input.size() == 2 && is_input_uuid(id) && valid_secret(secret_value),
	      "requestId and deviceSecret are required");
	auto &redis = d.sessions.redis();
	auto req = load(redis, id);
	auto &v = req.data;
	if (!constant_time_equal(text(v, "deviceSecretDigest"), digest(secret_value)))
		throw AppError(404, "Sign-in transfer not found");
	if (text(v, "state") != "approved" || !is_input_uuid(text(v, "approverUserId")))
		throw AppError(409, "This sign-in transfer is not approved yet");
	if (text(v, "kind") != "new_device" || !v.contains("joinerUserId") || !v.at("joinerUserId").is_null())
		throw AppError(403, "This sign-in transfer belongs to another account");
	if (!v.contains("approvalState"))
		throw AppError(409, "Sign-in transfer approval changed; start again");
	auto done = "federation:join:done:" + id, owner = random_uuid();
	if (redis
	        .eval("if redis.call('GET',KEYS[1])~=ARGV[1] then return 0 end; "
	              "if redis.call('SET',KEYS[2],ARGV[2],'PX',ARGV[3],'NX') then return 1 end;return 0",
	              {request_key(id), done}, {req.raw, owner, std::to_string(req.remaining())})
	        .integer != 1)
		throw AppError(409, "This sign-in transfer was already used");
	Json out;
	try {
		out = create_account(v);
	} catch (...) {
		redis.eval("if redis.call('GET',KEYS[1])==ARGV[1] then redis.call('DEL',KEYS[1]) end;return 1", {done},
		           {owner});
		throw;
	}
	v["state"] = "completed";
	redis.eval("if redis.call('GET',KEYS[1])==ARGV[1] and redis.call('GET',KEYS[2])==ARGV[2] then "
	           "redis.call('SET',KEYS[1],ARGV[3],'KEEPTTL'); redis.call('SET',KEYS[2],'1','KEEPTTL') end;return 1",
	           {request_key(id), done}, {req.raw, owner, v.dump()});
	return out;
}
Json join_new_device(AuthDeps &d, io::Database &tx, const Json &req, const std::string &user) {
	auto approver = text(req, "approverUserId");
	tx.query("SELECT id FROM users WHERE id=$1 FOR UPDATE", {approver});
	tx.query("SELECT f.id FROM account_federations f JOIN account_federation_members m ON m.federation_id=f.id "
	         "WHERE m.user_id=$1 FOR UPDATE OF f",
	         {approver});
	if (approval_state(tx, approver) != req.at("approvalState"))
		throw AppError(409, "Sign-in transfer approval changed; start again");
	if (req.contains("approvalDevice")) {
		const auto &approval = req.at("approvalState");
		Json claims{{"sub", approver}, {"role", approval.at("role")}, {"authEpoch", approval.at("epoch")},
		            {"mfaRevision", approval.at("mfaRevision")}, {"deviceId", req.at("approvalDevice").at("deviceId")},
		            {"authentication", req.at("approvalDevice").at("authentication")}};
		assert_user_session_current(tx, d.config, claims);
	}
	join_locked(d, tx, {user, {}, nullptr}, req, true);
	auto identity = load_service_identity(tx, user);
	if (!identity)
		conflict();
	tx.query("UPDATE users SET display_name=$2,display_name_source='federation',registration_origin=NULL WHERE id=$1",
	         {user, identity->display_name});
	if (req.at("expiresAt").get<std::int64_t>() <= core::now_ms())
		expired();
	return identity->display_name.empty() ? Json(nullptr) : Json(identity->display_name);
}
HttpReply federation_route(AuthDeps &d, const std::string &action, const std::string &body, const std::string &header,
                           const AuthRequestCtx &ctx) {
	if (body.size() > 8192)
		throw AppError(400, "Request body too large");
	auto p = lapilli::json::try_parse(body.empty() ? "{}" : body);
	if (!p)
		throw AppError(400, "Invalid JSON");
	return {200, transfer(d, ctx, action, *p, header), {}, {}};
}
} // namespace cr::app

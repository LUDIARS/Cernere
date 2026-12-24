// Domain: authentication
// @spec 顔認証の同意記録と失効指示
// Identity metadata only. No biometric material crosses these routes.
#include "app/identity.hpp"
#include "app/auth_code.hpp"
#include "app/command_util.hpp"
#include "app/face_policy.hpp"
#include "app/input_uuid.hpp"
#include "app/project_dispatch.hpp"
#include "core/integer.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"
#include <algorithm>
#include <set>

namespace cr::app::identity {
namespace {
const Json policy = lapilli::json::parse(policy_json);
const std::set<std::string> reasons{"withdrawn",       "left_facility",   "graduated",
                                    "account_deleted", "consent_expired", "staff_invalidated"};
/** 呼んだ相手。id は利用者 (道具なら持ち主)。サービスが自分の資格で呼んだときは id が空で、project に鍵が入る。 */
struct Principal {
	std::string id, service{}, project{};
};
std::string str(const Json &p, const char *key) {
	auto i = p.find(key);
	return i != p.end() && i->is_string() ? i->get<std::string>() : "";
}
Json nullable(const std::string &s) { return s.empty() ? Json(nullptr) : Json(s); }
HttpReply ok(Json body, int status = 200) { return {status, std::move(body), {}, {}}; }
std::string bearer(const std::string &header) {
	auto token = core::jwt::extract_bearer(header);
	if (!token)
		throw AppError(401, "Missing bearer token");
	return *token;
}
Principal current(AuthDeps &d, const std::string &header) {
	auto claims = verify_user_token(d.db, d.config, bearer(header), core::now_ms() / 1000);
	auto uid = str(claims, "sub");
	if (!is_input_uuid(uid))
		throw AppError(401, "Invalid user access token");
	return {uid};
}
Principal scope(AuthDeps &d, const std::string &header, const std::string &required) {
	auto denied = AppError(403, "Scope " + required + " is required");
	auto token = bearer(header);
	try {
		auto claims = core::jwt::verify_hs256(token, d.config.jwt_secret, core::now_ms() / 1000);
		core::jwt::check_tool_claims(claims);
		auto id = str(claims, "sub"), owner = str(claims, "owner");
		if (!is_input_uuid(id) || !is_uuid(owner))
			throw AppError(401, "Invalid bearer token subject");
		auto rows =
		    d.db.query("SELECT scopes FROM tool_clients WHERE id=$1 AND owner_user_id=$2 AND is_active", {id, owner});
		if (rows.empty())
			throw denied;
		auto keys = cmd::parse_jsonb(rows.rows.front()[0]);
		if (!keys.is_array() || std::find(keys.begin(), keys.end(), required) == keys.end())
			throw denied;
		return {owner, id};
	} catch (const core::jwt::JwtError &) {
	}
	// サービスは、管理者が service_scopes に宣言した操作だけを呼べる。
	if (verify_project_token_claims(d.config, token, core::now_ms() / 1000)) {
		auto project = require_export_auth(d.db, d.config, header, required);
		return {"", project.subject, project.project_key};
	}
	auto user = current(d, header);
	if (!is_effective_admin(d.db, user.id))
		throw denied;
	return user;
}
void audit(io::Database &db, const std::string &action, const Principal &who, const std::string &target,
           const std::string &facility, const std::string &reason = {}, const std::string &delegated = {}) {
	Json params = {{"targetUserId", target},
	               {"facilityId", nullable(facility)},
	               {"reason", nullable(reason)},
	               {"actor", who.id.empty() ? Json{{"kind", "service"}, {"id", who.service}} : Json{{"kind", "user"}, {"id", who.id}}},
	               {"actorServiceId", nullable(who.service)},
	               {"delegatedUserId", nullable(delegated)}};
	db.query("INSERT INTO operation_logs(id,user_id,session_id,method,params,status) "
	         "VALUES($1,$2,'identity:face',$3,$4::jsonb,'ok')",
	         {random_uuid(), who.id.empty() ? target : who.id, "identity." + action, params.dump()});
}
/** 一覧の読み取りの記録。operation_logs は利用者ごとの台帳なので、サービスの読み取りは認証の記録に残す。 */
void audit_read(io::Database &db, const std::string &action, const Principal &who, const std::string &facility) {
	if (who.id.empty())
		return log_auth_event("identity." + action, Json{{"projectKey", who.project}, {"clientId", who.service}, {"facilityId", facility}});
	audit(db, action, who, who.id, facility);
}
void expire(io::Database &db, const std::string &user = {}, const std::string &facility = {}) {
	db.query(
	    "WITH expired AS (UPDATE face_consents SET revoked_at=now() WHERE revoked_at IS NULL AND at<now()-interval "
	    "'8760 hours' "
	    "AND ($1::uuid IS NULL OR user_id=$1) AND ($2::uuid IS NULL OR facility_id=$2) RETURNING user_id,facility_id) "
	    "INSERT INTO face_revocations(id,user_id,facility_id,reason) SELECT "
	    "gen_random_uuid(),user_id,facility_id,'consent_expired' FROM (SELECT DISTINCT user_id,facility_id FROM "
	    "expired) e",
	    {user.empty() ? io::PgValue() : user, facility.empty() ? io::PgValue() : facility});
}
void retention(io::Database &db) { db.query("DELETE FROM face_revocations WHERE at<now()-interval '720 hours'"); }
void lock(io::Database &tx, const std::string &user) {
	tx.query("SELECT pg_advisory_xact_lock(hashtextextended('face-consent:'||$1::uuid::text,0))", {user});
}
Json create(io::Database &db, const std::string &user, const std::string &facility, const std::string &version) {
	if (version != str(policy,"version"))
		throw AppError(409, "current_policy_consent_required");
	Json result;
	db.transaction([&](io::Database &tx) {
		lock(tx, user);
		if (tx.query("SELECT role FROM organization_members WHERE organization_id=$1 AND user_id=$2 FOR SHARE",
		             {facility, user})
		        .empty())
			throw AppError(403, "User is not a member of this facility");
		auto at = core::to_iso8601(core::now_ms());
		auto row = tx.query("UPDATE face_consents SET at=$4 WHERE user_id=$1 AND facility_id=$2 AND policy_version=$3 "
		                    "AND revoked_at IS NULL RETURNING id",
		                    {user, facility, version, at});
		auto id = row.empty() ? random_uuid() : *row.rows.front()[0];
		if (row.empty()) {
			tx.query(
			    "UPDATE face_consents SET revoked_at=$3 WHERE user_id=$1 AND facility_id=$2 AND revoked_at IS NULL",
			    {user, facility, at});
			tx.query("INSERT INTO face_consents(id,user_id,facility_id,policy_version,at) VALUES($1,$2,$3,$4,$5)",
			         {id, user, facility, version, at});
		}
		audit(tx, "face_consent.create", {user}, user, facility, version);
		result = Json{{"consentId", id}, {"at", at}};
	});
	return result;
}
Json revoke(io::Database &db, const Principal &who, const std::string &user, const std::string &facility,
            const std::string &reason = "withdrawn", const std::string &reviewer = {}) {
	Json result;
	db.transaction([&](io::Database &tx) {
		lock(tx, user);
		if (!reviewer.empty() && tx.query("SELECT role FROM organization_members WHERE organization_id=$1 AND "
		                                  "user_id=$2 AND role IN ('owner','admin','maintainer') FOR SHARE",
		                                  {facility, reviewer})
		                             .empty())
			throw AppError(403, "Face template reviewer role is required");
		Json facilities = Json::array();
		if (facility.empty()) {
			auto rows = tx.query("SELECT DISTINCT facility_id FROM face_consents WHERE user_id=$1", {user});
			for (auto &r : rows.rows)
				facilities.push_back(*r[0]);
		} else
			facilities.push_back(facility);
		auto revoked = tx.query("UPDATE face_consents SET revoked_at=now() WHERE user_id=$1 AND ($2::uuid IS NULL OR "
		                        "facility_id=$2) AND revoked_at IS NULL RETURNING id",
		                        {user, facility.empty() ? io::PgValue() : facility});
		for (auto &id : facilities)
			tx.query("INSERT INTO face_revocations(id,user_id,facility_id,reason) VALUES($1,$2,$3,$4)",
			         {random_uuid(), user, id.get<std::string>(), reason});
		audit(tx, "face_consent.revoke", who, user, facility, reason, reviewer);
		result = Json{{"ok", true}, {"revoked", revoked.size()}, {"facilities", facilities}};
	});
	return result;
}
Json consents(io::Database &db, const std::string &user, const std::string &facility) {
	expire(db, user, facility);
	auto rows = db.query("SELECT user_id,facility_id,id,policy_version," + cmd::iso("at") + "," +
	                         cmd::iso("revoked_at") + " FROM face_consents WHERE " +
	                         (user.empty() ? "facility_id=$1 ORDER BY at" : "user_id=$1 AND revoked_at IS NULL"),
	                     {user.empty() ? facility : user});
	Json out = Json::array();
	for (auto &r : rows.rows) {
		Json item = {{"consentId", *r[2]}, {"policyVersion", *r[3]}, {"at", *r[4]}};
		if (user.empty()) {
			item["userId"] = *r[0];
			item["revokedAt"] = cmd::nullable(r[5]);
		} else {
			item["facilityId"] = *r[1];
			item["reconsentRequired"] = *r[3] != str(policy,"version");
		}
		out.push_back(item);
	}
	return Json{{user.empty() ? "consents" : "items", out}};
}
bool valid_create(const Json &p) {
	auto version = lapilli::text::js_trim(str(p, "policyVersion"));
	return p.is_object() && p.size() == 2 && is_input_uuid(str(p, "facilityId")) && !version.empty() &&
	       lapilli::text::to_utf16(version).size() <= 128;
}
std::string hint(const std::string &name, const std::string &id) {
	std::string result;
	bool start = true;
	for (auto ch : lapilli::text::to_utf16(name)) {
		if (lapilli::text::js_trim(lapilli::text::to_utf8(std::u16string(1, ch))).empty()) {
			start = true;
			continue;
		}
		if (start)
			result += lapilli::text::to_utf8(std::u16string(1, ch)) + ".";
		start = false;
	}
	return (result.empty() ? "user" : result) + " / " + id.substr(id.size() - 2);
}
} // namespace
void purge(io::Database &db) {
	expire(db);
	retention(db);
}
void validate_payload(const std::string &op, const Json &p) {
	if (p.is_object() &&
	    (op == "identity-face-consent-create" ? valid_create(p)
	                                          : p.empty() || (op == "identity-face-consent-revoke" && p.size() == 1 &&
	                                                          is_input_uuid(str(p, "facilityId")))))
		return;
	throw AppError(400, "Invalid identity payload");
}
Json scoped(io::Database &db, const std::string &op, const std::string &user, const Json &p) {
	auto facility = str(p, "facilityId");
	if (op == "identity-organizations") {
		auto rows = db.query("SELECT o.id,o.name,m.role FROM organization_members m JOIN organizations o ON "
		                     "o.id=m.organization_id WHERE m.user_id=$1 LIMIT 1001",
		                     {user});
		if (rows.size() > 1000)
			throw AppError(503, "Organization membership capacity exceeded", "identity_result_capacity");
		Json items = Json::array();
		for (auto &r : rows.rows)
			items.push_back(Json{{"id", *r[0]}, {"name", *r[1]}, {"role", *r[2]}});
		return Json{{"items", items}};
	}
	if (op == "identity-face-consent-status")
		return consents(db, user, {});
	if (op == "identity-face-consent-revoke")
		return revoke(db, {user}, user, facility);
	if (op != "identity-face-consent-create")
		throw AppError(404, "Unknown scoped identity operation");
	auto version = lapilli::text::js_trim(str(p, "policyVersion"));
	auto result = create(db, user, facility, version);
	result["facilityId"] = facility;
	result["policyVersion"] = version;
	return result;
}
HttpReply route(AuthDeps &d, const std::string &op, const std::string &body, const std::string &header,
                const std::string &query) {
	Json q = Json::object();
	for (auto &[name, value] : lapilli::url::parse_query(query))
		q[name] = value;
	auto facility = str(q, "facilityId");
	if (op == "roster") {
		require_export_auth(d.db, d.config, header, "identity-roster:read");
		if (q.size() != 1 || !is_input_uuid(facility))
			throw AppError(400, "facilityId is required");
		auto rows = d.db.query("SELECT u.id,u.display_name,m.role FROM organization_members m JOIN users u ON "
		                       "u.id=m.user_id WHERE m.organization_id=$1",
		                       {facility});
		Json users = Json::array();
		for (auto &r : rows.rows)
			users.push_back(
			    Json{{"userId", *r[0]}, {"hint", hint(r[1].value_or(""), *r[0])}, {"roles", Json::array({*r[2]})}});
		return ok(Json{{"users", users}});
	}
	if (op == "passkey-export") {
		// 会場 (Ostiarius) が、つながらない間もパスキーを確かめるための公開鍵。名簿と同じく、その施設の所属者の分だけを渡す。
		// Node 版は facilityId が無いと全員分を返す。C++ 版は断る (PORTING.md §4)。
		require_export_auth(d.db, d.config, header, "passkey:export");
		if (!is_input_uuid(facility))
			throw AppError(400, "facilityId is required");
		// 無い施設に「所属者 0 人」と答えると、受け取った会場が控えを空にしてしまう。
		const auto known = d.db.query("SELECT id FROM organizations WHERE id=$1", {facility});
		if (known.empty())
			throw AppError(404, "Facility not found");
		const auto rows = d.db.query("SELECT p.user_id,p.credential_id,replace(encode(p.public_key,'base64'),E'\\n',''),"
		                             "p.counter::text,p.transports::text,m.role,m.organization_id "
		                             "FROM organization_members m JOIN passkeys p ON p.user_id=m.user_id "
		                             "WHERE m.organization_id=$1 AND p.revoked_at IS NULL ORDER BY p.credential_id",
		                             {facility});
		Json credentials = Json::array();
		for (const auto &r : rows.rows) {
			Json transports = cmd::parse_jsonb(r[4]);
			credentials.push_back(Json{{"userId", *r[0]},
			                           {"credentialId", *r[1]},
			                           {"publicKey", *r[2]},
			                           {"counter", core::require_integer<std::int64_t>(*r[3])},
			                           {"transports", transports.is_array() ? std::move(transports) : Json::array()},
			                           {"roles", Json::array({*r[5]})},
			                           {"facilityIds", Json::array({*r[6]})}});
		}
		return ok(Json{{"facilityId", *known.rows[0][0]}, {"credentials", std::move(credentials)}}); // facilityId = この施設の全部、の印
	}
	if (op == "face-revocations") {
		auto who = scope(d, header, "face-revocation:read");
		auto since = lapilli::text::js_trim(str(q, "since"));
		if (!is_input_uuid(facility) || q.size() != (q.contains("since") ? 2U : 1U) ||
		    (q.contains("since") && (since.empty() || since.size() > 64)))
			throw AppError(400, "facilityId is required");
		if (!since.empty() && !core::parse_iso8601(since))
			throw AppError(400, "since must be an ISO timestamp");
		retention(d.db);
		auto rows = d.db.query("SELECT user_id,facility_id,reason," + cmd::iso("at") +
		                           " FROM face_revocations WHERE facility_id=$1 AND at>greatest(now()-interval '720 "
		                           "hours',$2::timestamptz) ORDER BY at",
		                       {facility, since.empty() ? io::PgValue() : since});
		Json result = Json::array();
		for (auto &r : rows.rows)
			result.push_back(Json{{"userId", *r[0]}, {"facilityId", *r[1]}, {"reason", *r[2]}, {"at", *r[3]}});
		audit_read(d.db, "face_revocation.read", who, facility);
		return ok(Json{{"revocations", result}});
	}
	auto invalid = AppError(400, "Invalid face consent request");
	if (!q.empty() && (q.size() != 1 || !is_input_uuid(facility)))
		throw invalid;
	if (op == "face-consent/policy")
		return ok(policy);
	if (op == "face-consents") {
		auto who = scope(d, header, "face-consent:read");
		if (facility.empty())
			throw AppError(400, "facilityId is required");
		auto result = consents(d.db, {}, facility);
		audit_read(d.db, "face_consent.read", who, facility);
		return ok(result);
	}
	if (op == "face-consent/status")
		return ok(consents(d.db, current(d, header).id, {}));
	if (op == "withdraw") {
		auto who = current(d, header);
		return ok(revoke(d.db, who, who.id, facility));
	}
	if (op != "face-consent" && op != "face-consent/revoke")
		throw AppError(404, "Unknown face consent route");
	bool service = op == "face-consent/revoke";
	auto who = service ? scope(d, header, "face-consent:revoke") : current(d, header);
	auto p = lapilli::json::try_parse(body.empty() ? "{}" : body);
	if (!p)
		throw AppError(400, "Invalid JSON");
	facility = str(*p, "facilityId");
	if (service) {
		auto target = str(*p, "userId"), reviewer = str(*p, "revokedBy");
		auto reason = p->contains("reason") ? lapilli::text::js_trim(str(*p, "reason")) : "withdrawn";
		if (p->size() != (p->contains("reason") ? 4U : 3U) || !is_input_uuid(target) || !is_input_uuid(reviewer) ||
		    !is_input_uuid(facility) || reason.empty() || lapilli::text::to_utf16(reason).size() > 64)
			throw invalid;
		if (!reasons.contains(reason))
			throw AppError(400, "Unsupported revocation reason");
		return ok(revoke(d.db, who, target, facility, reason, reviewer));
	}
	if (!valid_create(*p))
		throw invalid;
	return ok(create(d.db, who.id, facility, lapilli::text::js_trim(str(*p, "policyVersion"))), 201);
}
} // namespace cr::app::identity

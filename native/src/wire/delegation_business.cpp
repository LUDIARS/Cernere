// Domain: service-link
// @spec cc.business.v2 (isolated adapter)
#include "wire/delegation_internal.hpp"

namespace cr::app::connect {
Json checked_business_operator(io::Database&, ProjectCommandContext&, const std::string&);
}

namespace cr::wire::delegation {
namespace {
constexpr auto version = "cc.business.v2";

void shape(const Json& obj, std::initializer_list<const char*> names) {
	require(obj.is_object() && obj.size() == names.size(), 400);
	for (const auto* name : names) require(obj.contains(name), 400);
}

std::int64_t number(const Json& obj, const char* key) {
	const auto& n = obj.at(key);
	require(n.is_number_integer() && n >= 0 && n <= 9007199254740991LL, 400);
	return n.get<std::int64_t>();
}

std::int64_t seconds(const Json& obj, const char* key) {
	return core::parse_iso8601(field(obj, key)).value() / 1000;
}

void opaque(const Json& obj, const char* key) {
	const auto s = field(obj, key);
	require(!s.empty() && s.size() <= 256 &&
	        s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_:.") == std::string::npos, 400);
}

Json normalized_intent(const Json& raw) {
	shape(raw, {"requestId","scope","operation","version","task","run","attempt","resource","limitMicros"});
	for (const auto* name : {"requestId","resource","scope"}) opaque(raw, name);
	for (const auto* name : {"operation","version"}) require(number(raw, name) > 0, 400);
	const bool delegate = raw.at("scope") == "nexus:delegate";
	const auto amount = number(raw, "limitMicros");
	require(delegate || amount == 0, 400);
	for (const auto* name : {"task","run","attempt"}) {
		if (delegate) opaque(raw, name);
		else require(raw.at(name).is_null(), 400);
	}
	Json intent;
	for (const auto* name : {"requestId","scope","operation","version","task","run","attempt","resource","limitMicros"})
		intent[name] = raw.at(name);
	return intent;
}

Json normalized_binding(const Json& raw) {
	shape(raw, {"generation","connectionId","senderId"});
	require(uuid(field(raw, "connectionId")) && number(raw,"generation") > 0, 400);
	opaque(raw, "senderId");
	return Json{{"generation", number(raw, "generation")}, {"connectionId", raw.at("connectionId")}, {"senderId", raw.at("senderId")}};
}

std::string operator_digest(const Json& in) {
	const auto token = field(in, "operatorToken");
	require(token.starts_with("cop_") && token.size() <= 128, 401);
	return lapilli::crypto::sha256_hex(token);
}
} // namespace

Json Authority::terms(const Json& c) const {
	Json route;
	for (const auto* key : {"site","runner","provider","profile","model","project","contract"}) route[key] = c.at(key);
	return Json{{"consentId", c.at("grantId")}, {"revision", c.at("consentVersion")}, {"issuer", c.at("iss")},
	            {"userId", c.at("sub")}, {"tenantKind", c.at("tenantKind")}, {"tenantId", c.at("tenantId")},
	            {"membershipRole", c.at("membershipRole")}, {"projectKey", c.at("projectKey")},
	            {"recipient", c.at("receiver")}, {"actor", c.at("actor")}, {"service", c.at("sender")},
	            {"peerKey", c.at("keyHash")}, {"route", route}, {"scopes", Json::array({c.at("scope")})},
	            {"dataClass", c.at("dataClass")}, {"currency", c.at("currency")}, {"maxMicros", c.at("budgetMicros")},
	            {"maxUses", c.at("maxUses")}, {"expiresAt", seconds(c, "exp")}};
}

Json Authority::business(app::ProjectCommandContext& ctx, const std::string& action, const Json& in) {
	require(ctx.verified_project && ctx.verified_project->project_key == ctx.project_key, 401);
	require(field(in, "v") == version, 400);
	const bool verify = action == "grant_verify", revoke_now = action == "grant_revoke", rebind = action == "grant_rebind";
	if (verify) shape(in, {"v","grantRef","binding","intent"});
	else if (revoke_now) shape(in, {"v","operatorToken","consentId","revision"});
	else if (rebind) shape(in, {"v","operatorToken","consentId","revision","binding","previousGeneration"});
	else {
		require(action == "grant", 400);
		shape(in, {"v","operatorToken","consentId","revision","binding","intent"});
	}
	const auto ref = verify ? field(in, "grantRef") : app::random_uuid();
	const auto binding = revoke_now ? Json() : normalized_binding(in.at("binding"));
	const auto intent = revoke_now || rebind ? Json() : normalized_intent(in.at("intent"));
	require(uuid(ref), 400);
	Json out;
	transaction(db_, [&](io::Database& tx) {
		require(config_.paseto && config_.connect_owner, 503);
		const auto now = core::now_ms() / 1000;
		Json request;
		if (verify) {
			const auto row = tx.query("SELECT signed_request FROM cr_operation_proof WHERE ref=$1", {ref});
			require(!row.empty(), 401);
			request = verified(*config_.paseto, *row.at(0,"signed_request"), consent_audience, "delegation_reference");
			require(request.at("ref") == ref && request.at("intent") == intent && request.at("binding") == binding);
		}
		const auto id = field(verify ? request : in, "consentId");
		require(uuid(id), 400);
		const auto hash = verify ? field(request, "operatorDigest") : operator_digest(in);
		require(digest(hash), 401);
		const auto row = tx.query("SELECT operator_digest,owner_id,consent FROM cr_delegation WHERE id=$1 FOR UPDATE", {id});
		require(!row.empty(), 401);
		const auto op = app::connect::checked_business_operator(tx, ctx, hash);
		const auto record = verified(*config_.paseto, *row.at(0, "consent"), consent_audience, "delegation_consent");
		require(field(record, "grantId") == id && record.at("sub") == *row.at(0, "owner_id") &&
		        record.at("sub") == config_.connect_owner->user && record.at("iss") == op.at("issuer") &&
		        op.at("userId") == record.at("sub") && op.at("scope") == "operator:identity");
		for (const auto* key : {"projectKey","tenantKind","tenantId","membershipRole","authEpoch","mfaRevision"})
			require(op.at(key) == record.at(key));
		require(verify || number(in, "revision") == record.at("consentVersion"), 409);
		if (revoke_now) {
			tx.query("UPDATE cr_delegation SET revoked_at=coalesce(revoked_at,clock_timestamp()),ticket_digest=NULL,"
			         "ticket_until=NULL WHERE id=$1", {id});
			invalidate(id);
			out = Json{{"revoked", true}, {"revision", record.at("consentVersion")}};
			return;
		}
		require(op.at("authTime") == record.at("authTime"), 401);
		const auto owner = row.at(0, "operator_digest");
		if (owner) require(*owner == hash, 401);
		else {
			require(!verify, 401);
			tx.query("UPDATE cr_delegation SET operator_digest=$2 WHERE id=$1", {id, hash});
		}
		const auto grant = current(tx, id, rebind);
		require(binding.at("senderId") == record.at("senderId"));
		const auto until = std::min({grant.expires / 1000, number(op, "authExpiresAt"), number(op, "expiresAt"),
		                             ctx.verified_project->exp, now + 30});
		require(now < until, 410);
		if (rebind) {
			require(!grant.link->live() && grant.epoch < 2147483647 && number(in,"previousGeneration") == grant.epoch &&
			        number(binding,"generation") == grant.epoch + 1, 409);
			const auto connection = field(binding,"connectionId");
			const auto link = channel(connection);
			require(link && link->live() && link->generation == field(record,"senderGeneration"), 401);
			std::string previous;
			{
				const std::lock_guard lock(mutex_);
				const auto it = pending_.find(id);
				require(it != pending_.end() && it->second.connection == connection && it->second.until > Clock::now(), 401);
				previous = it->second.digest;
				pending_.erase(it);
			}
			const auto signed_binding = core::paseto::sign(*config_.paseto,
			    Json{{"kind","delegation_binding"}, {"aud",consent_audience}, {"grantId",id}, {"connectionId",connection},
			         {"epoch",grant.epoch+1}, {"iat",core::to_iso8601(now*1000)}, {"exp",record.at("exp")}});
			require(!tx.query("UPDATE cr_delegation SET epoch=epoch+1,connection_id=$2,binding=$3,ticket_digest=NULL,"
			                  "ticket_until=NULL WHERE id=$1 AND ticket_digest=$4 AND ticket_until>clock_timestamp() RETURNING id",
			                  {id,connection,signed_binding,previous}).empty(), 401);
			invalidate(id);
			require(link->live() && core::now_ms()/1000 < until, 401);
			out = Json{{"generation", grant.epoch + 1}};
			return;
		}
		require(binding.at("generation") == grant.epoch && binding.at("connectionId") == grant.channel_id);
		for (const auto* key : {"scope","operation","version","resource"}) require(intent.at(key) == record.at(key));
		require(number(intent,"limitMicros") <= policy_.budget_micros);
		const auto request_id = field(intent, "requestId");
		if (!verify) {
			const auto existing = tx.query("SELECT ref,signed_request FROM cr_operation_proof WHERE request_id=$1", {request_id});
			if (existing.empty()) {
				const auto token = core::paseto::sign(*config_.paseto,
				    Json{{"kind","delegation_reference"}, {"aud",consent_audience}, {"ref", ref}, {"consentId",id},
				         {"operatorDigest",hash}, {"operatorGeneration",op.at("revocationGeneration")},
				         {"binding",binding}, {"intent",intent}, {"iat",core::to_iso8601(now*1000)}, {"exp",core::to_iso8601(until*1000)}});
				tx.query("INSERT INTO cr_operation_proof(ref,grant_id,request_id,signed_request) VALUES($1,$2,$3,$4)",
				         {ref,id,request_id,token});
				out = Json{{"grantRef",ref}, {"expiresAt",until}};
			} else {
				const auto found = verified(*config_.paseto, *existing.at(0,"signed_request"), consent_audience, "delegation_reference");
				require(found.at("consentId") == id && found.at("operatorDigest") == hash && found.at("binding") == binding &&
				        found.at("intent") == intent && found.at("ref") == *existing.at(0,"ref") &&
				        found.at("operatorGeneration") == op.at("revocationGeneration"), 409);
				out = Json{{"grantRef",found.at("ref")}, {"expiresAt",seconds(found,"exp")}};
			}
		} else {
			require(request.at("operatorGeneration") == op.at("revocationGeneration"), 401);
			require(!tx.query("UPDATE cr_operation_proof SET consumed_at=clock_timestamp() WHERE ref=$1 AND grant_id=$2 "
			                  "AND request_id=$3 AND consumed_at IS NULL RETURNING ref", {ref,id,request_id}).empty(), 409);
			const auto expiry = std::min(until, seconds(request,"exp"));
			// Echo the checked verifier snapshot in its original member order. Cc uses ordered_json.
			Json proof{{"typ",version}, {"iss",record.at("iss")}, {"sub",record.at("sub")}, {"aud",policy_.audience},
			           {"jti",app::random_uuid()}, {"iat",core::to_iso8601(now*1000)}, {"exp",core::to_iso8601(expiry*1000)},
			           {"consent",terms(record)}, {"binding",in.at("binding")}, {"intent",in.at("intent")}};
			for (const auto* key : {"authEpoch","mfaRevision","credentialGeneration","revocationGeneration","authExpiresAt"})
				proof[key] = op.at(key);
			out = Json{{"proof",core::paseto::sign(*config_.paseto, proof)}};
			require(core::now_ms()/1000 < expiry, 410);
		}
		grant.check();
		require(core::now_ms()/1000 < until && app::connect::checked_business_operator(tx,ctx,hash) == op, 401);
	});
	return out;
}

void Authority::register_project_commands(app::ProjectDispatcher& dispatcher) {
	for (const std::string action : {"grant", "grant_verify", "grant_revoke", "grant_rebind"})
		dispatcher.add("operator", action, [this, action](app::ProjectCommandContext& ctx, const Json& input) {
			require(ctx.verified_project != nullptr, 401);
			sessions_.check_rate_limit("business:" + ctx.project_key, 120, 60);
			return business(ctx, action, input);
		});
}
} // namespace cr::wire::delegation

// Domain: service-link
// @spec Cr 業務認可の候補
#include "wire/delegation_internal.hpp"

#include "app/service_connect.hpp"
#include "core/integer.hpp"
#include "core/jwt.hpp"
#include "lapilli/url.hpp"

namespace cr::wire::delegation {
namespace {
using lapilli::crypto::sha256_hex;

void owner_session(const app::CommandContext& ctx, const app::Config& config) {
	require(!ctx.verified_claims && uuid(ctx.session_id) && config.connect_owner &&
	        config.connect_owner->user == ctx.user_id);
	const auto current = ctx.sessions.get_user_state(ctx.user_id);
	require(current && current->user_id == ctx.user_id && current->session_id == ctx.session_id && current->state == "logged_in", 401);
}

std::string grant_id(const Json& payload) {
	const auto id = field(payload, "grantId");
	require(payload.size() == 1 && uuid(id), 400);
	return id;
}

std::string pending(const std::string& resource) {
	return "delegation:pending:" + resource;
}
} // namespace

Authority::Authority(io::Database& db, app::SessionStore& sessions, const app::Config& config, Policy policy)
    : db_(db), sessions_(sessions), config_(config), policy_(std::move(policy)) {
	const auto issuer = lapilli::url::parse(config_.oidc_issuer);
	require(issuer && issuer->protocol == "https:" && issuer->origin() == config_.oidc_issuer &&
	        config_.paseto && config_.connect_owner && config_.connect_owner->issuer == config_.oidc_issuer &&
	        uuid(config_.connect_owner->user) && (uuid(config_.connect_owner->tenant) || config_.connect_owner->tenant == "personal") &&
	        app::connect::is_connectable(config_, config_.connect_owner->host), 503);
	for (const auto* name : {&policy_.sender, &policy_.audience, &policy_.site, &policy_.runner, &policy_.provider, &policy_.model,
	                         &policy_.profile, &policy_.project, &policy_.contract, &policy_.resource, &policy_.data_class,
	                         &policy_.actor, &policy_.sender_id})
		require(!name->empty() && name->size() <= 128 &&
		        name->find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-") == std::string::npos, 503);
	require(!policy_.operations.empty() && (policy_.currency == "JPY" || policy_.currency == "USD" || policy_.currency == "EUR"), 503);
	for (const auto& [scope, code] : policy_.operations)
		require(ordinary(scope) && code.first > 0 && code.first <= 65535 && code.second > 0 && code.second <= 65535, 503);
	require(digest(policy_.sender_key) && digest(policy_.receiver_key) && policy_.sender != policy_.audience &&
	        policy_.sender_key != policy_.receiver_key && policy_.consent_version > 0 && policy_.consent_version <= 2147483647 &&
	        policy_.budget_micros >= 0 && policy_.budget_micros <= 9007199254740991LL &&
	        policy_.max_uses > 0 && policy_.max_uses <= 1000000, 503);
}

// Re-read the Cr principal, actual #232 binding, service pair and current keys.
// Hold shared locks through the same transaction as issue/consume. Row versions
// keep a remove-and-rejoin or a restored role from reviving an older consent.
Json Authority::facts(io::Database& tx, const std::string& user) {
	require(config_.connect_owner && config_.paseto, 503);
	const auto& pin = *config_.connect_owner;
	require(user == pin.user && pin.issuer == config_.oidc_issuer);
	const auto state = sessions_.get_user_state(user);
	require(state && state->user_id == user && state->state == "logged_in" && uuid(state->session_id), 401);
	app::SessionStore bound(sessions_.redis(), tx, config_);
	const auto session = bound.get_session(state->session_id);
	require(session && session->id == state->session_id && session->user_id == user, 401);
	const auto claims = app::verify_user_token(tx, config_, session->access_token, core::now_ms() / 1000);
	require(claims == session->authorization && claims.contains("authentication") &&
	        core::jwt::is_authentication_evidence(claims.at("authentication")) &&
	        claims.at("authentication").at("amr") == Json::array({"pop", "mfa"}), 401);
	const auto account = app::current_user_state(tx, user);
	require(!account.federation_subject && account.effective_access_status == "active" && account.own_role == "admin");
	const bool personal = pin.tenant == "personal";
	std::string membership;
	if (!personal) {
		const auto member = tx.query("SELECT m.xmin::text AS member_version,o.xmin::text AS org_version "
		                             "FROM organization_members m JOIN organizations o ON o.id=m.organization_id "
		                             "WHERE m.user_id=$1 AND o.id=$2 AND m.role='owner' FOR SHARE OF m,o", {user, pin.tenant});
		require(member.size() == 1);
		membership = "/" + *member.at(0, "member_version") + "/" + *member.at(0, "org_version");
	}
	const auto snapshot = tx.query(
	    "SELECT concat_ws('/',u.xmin,r.xmin,s.xmin,d.xmin,k.xmin,b.xmin,p.xmin) AS revision, "
	    "s.credential_generation AS sender_gen,d.credential_generation AS receiver_gen, "
	    "(extract(epoch FROM least(k.expires_at,b.expires_at))*1000)::bigint AS key_expiry "
	    "FROM users u "
	    "JOIN concordia_registration_reservation r ON r.owner_id=u.id AND r.tenant=$2 "
	    "JOIN managed_projects s ON s.key=r.project_key "
	    "JOIN service_transport_keys k ON k.project_key=s.key "
	    "JOIN managed_projects d ON d.storage_slug=$6 "
	    "JOIN service_transport_keys b ON b.project_key=d.key "
	    "JOIN relay_pairs p ON p.from_project_key=s.key AND p.to_project_key=d.key "
	    "WHERE u.id=$1 AND u.role='admin' AND u.access_status='active' "
	    "AND r.issuer=$3 AND r.host=$4 AND s.storage_slug=$5 AND s.is_active AND d.is_active AND p.is_active "
	    "AND s.schema_definition->>'connected_host'=r.host AND s.schema_definition->>'operator_tenant'=r.tenant "
	    "AND k.fingerprint=$7 AND k.revoked_at IS NULL AND k.expires_at>clock_timestamp() "
	    "AND b.fingerprint=$8 AND b.revoked_at IS NULL AND b.expires_at>clock_timestamp() "
	    "FOR SHARE OF u,r,s,d,k,b,p",
	    {user, pin.tenant, pin.issuer, pin.host, policy_.sender, policy_.audience, policy_.sender_key, policy_.receiver_key});
	require(snapshot.size() == 1);
	const auto keys = tx.query("SELECT id FROM passkeys WHERE user_id=$1 AND revoked_at IS NULL ORDER BY id FOR SHARE", {user});
	require(!keys.empty());
	std::string revision = snapshot.at(0, "revision").value() + membership;
	for (const auto& key : keys.rows) revision += "/" + key[0].value();
	const auto until = std::min({core::parse_iso8601(session->expires_at).value_or(0),
	                             claims.at("exp").get<std::int64_t>() * 1000,
	                             core::require_integer<std::int64_t>(snapshot.at(0, "key_expiry").value())});
	require(until > core::now_ms(), 401);
	return Json{{"iss", pin.issuer}, {"sub", user}, {"tenantKind", personal ? "personal" : "organization"},
	            {"tenantId", personal ? user : pin.tenant}, {"membershipRole", personal ? Json(nullptr) : Json("owner")},
	            {"authEpoch", claims.at("authEpoch")}, {"mfaRevision", claims.at("mfaRevision")},
	            {"authTime", claims.at("authentication").at("authTime")},
	            {"projectKey", app::connect::project_key(*app::connect::find_kind("concordia"), pin.host)},
	            {"profile", policy_.profile}, {"project", policy_.project}, {"contract", policy_.contract},
	            {"currency", policy_.currency}, {"dataClass", policy_.data_class}, {"resource", policy_.resource},
	            {"actor", policy_.actor}, {"senderId", policy_.sender_id},
	            {"sender", policy_.sender}, {"keyHash", policy_.sender_key}, {"receiver", policy_.audience},
	            {"receiverKeyHash", policy_.receiver_key}, {"site", policy_.site}, {"runner", policy_.runner},
	            {"provider", policy_.provider}, {"model", policy_.model}, {"consentVersion", policy_.consent_version},
	            {"budgetMicros", policy_.budget_micros}, {"maxUses", policy_.max_uses},
	            {"senderGeneration", *snapshot.at(0, "sender_gen")}, {"receiverGeneration", *snapshot.at(0, "receiver_gen")},
	            {"authUntil", core::to_iso8601(until)}, {"revision", sha256_hex(revision)},
	            {"sessionDigest", sha256_hex(session->id + "/" + session->access_token)}};
}

Json Authority::preview(app::CommandContext& ctx, const Json& input) {
	owner_session(ctx, config_);
	const auto id = field(input, "connectionId"), scope = field(input, "scope");
	require(input.size() == 2 && uuid(id), 400);
	require(ordinary(scope) && policy_.operations.contains(scope));
	const auto link = channel(id);
	require(link && link->live() && link->service == policy_.sender && link->fingerprint == policy_.sender_key);
	Json consent;
	transaction(db_, [&](io::Database& tx) {
		consent = facts(tx, ctx.user_id);
	});
	const auto now = core::now_ms();
	const auto until = std::min(now + 900000, core::parse_iso8601(field(consent,"authUntil")).value());
	consent.update(Json{{"kind", "delegation_consent"}, {"aud", consent_audience}, {"scope", scope},
	                    {"operation", policy_.operations.at(scope).first}, {"version", policy_.operations.at(scope).second},
	                    {"grantId", app::random_uuid()}, {"connectionId", id},
	                    {"iat", core::to_iso8601(now)}, {"exp", core::to_iso8601(until)}});
	const auto serialized = consent.dump();
	const auto resource = sha256_hex(serialized);
	require(sessions_.redis().set_ex_nx(pending(resource), serialized, 120), 503);
	consent.erase("sessionDigest");
	return Json{{"resource", resource}, {"terms", consent}};
}

Json Authority::approve(app::CommandContext& ctx, const Json& input) {
	owner_session(ctx, config_);
	const auto resource = field(input, "resource");
	require(input.size() == 1 && digest(resource), 400);
	// Dispatcher already consumed the WebAuthn action proof for this precise digest and WS.
	const auto raw = sessions_.redis().getdel(pending(resource));
	require(raw && sha256_hex(*raw) == resource, 401);
	const auto consent = lapilli::json::parse_strict(*raw);
	const auto id = field(consent, "grantId"), connection = field(consent, "connectionId");
	const auto link = channel(connection);
	transaction(db_, [&](io::Database& tx) {
		const auto current_facts = facts(tx, ctx.user_id);
		for (const auto& [name, value] : current_facts.items()) require(consent.at(name) == value);
		require(link && link->generation == field(consent, "senderGeneration"));
		const auto signed_consent = core::paseto::sign(*config_.paseto, consent);
		tx.query("INSERT INTO cr_delegation(id,owner_id,consent,connection_id) VALUES($1,$2,$3,$4)",
		         {id, ctx.user_id, signed_consent, connection});
		require(link && link->live() && core::parse_iso8601(field(consent, "exp")).value() > core::now_ms(), 401);
	});
	return Json{{"grantId", id}, {"expiresAt", consent.at("exp")}};
}

Json Authority::inspect(app::CommandContext& ctx, const Json& input) {
	owner_session(ctx, config_);
	const auto id = grant_id(input);
	Json out;
	transaction(db_, [&](io::Database& tx) {
		const auto grant = current(tx, id);
		require(grant.consent.at("sub") == ctx.user_id);
		out = grant.consent;
		out.erase("sessionDigest");
		out["connectionId"] = grant.channel_id;
		out["epoch"] = grant.epoch;
	});
	return out;
}

Json Authority::revoke(app::CommandContext& ctx, const Json& input) {
	owner_session(ctx, config_);
	const auto id = grant_id(input);
	transaction(db_, [&](io::Database& tx) {
		const auto result = tx.query("UPDATE cr_delegation SET revoked_at=coalesce(revoked_at,clock_timestamp()), "
		                             "ticket_digest=NULL,ticket_until=NULL WHERE id=$1 AND owner_id=$2 RETURNING id",
		                             {id, ctx.user_id});
		require(!result.empty());
		invalidate(id);
	});
	return Json{{"revoked", true}};
}

void Authority::register_owner_commands(app::Dispatcher& dispatcher) {
	dispatcher.declare_module("delegation", "Unknown delegation action", true);
	const auto add = [&](const char* action, auto handler) {
		dispatcher.add("delegation", action, [this, handler](app::CommandContext& ctx, const Json& input) {
			return (this->*handler)(ctx, input);
		});
	};
	add("preview", &Authority::preview);
	add("approve", &Authority::approve);
	add("inspect", &Authority::inspect);
	add("revoke", &Authority::revoke);
}

} // namespace cr::wire::delegation

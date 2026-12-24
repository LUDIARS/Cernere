// Domain: authentication
// @implements SPEC-MFA-ONSITE
// @implements SPEC-VENUE-REGISTRATION
#include <set>
// Administrative registry and independent venue-registration challenges.
#include "app/auth_code.hpp"
#include "app/command_util.hpp"
#include "app/input_uuid.hpp"
#include "app/mfa.hpp"
#include "app/onsite.hpp"
#include "app/project_dispatch.hpp"
#include "app/user_session.hpp"
#include "core/client_ip.hpp"
#include "core/jwt.hpp"
#include "core/openssl_bytes.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"
#include <algorithm>
#include <memory>
#include <openssl/pem.h>

namespace cr::app {
namespace {
bool identifier(const std::string &id) {
	return !id.empty() && id.size() <= 128 &&
	       id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUV"
	                            "WXYZ0123456789._:-") == id.npos;
}
std::string lan_url(const std::string &raw) {
	auto u = lapilli::url::parse(raw);
	if (!u)
		throw AppError(400, "lanUrl must be an absolute https URL");
	if (u->protocol != "https:" || u->hostname.empty() || !u->username.empty() || !u->password.empty() ||
	    raw.find_first_of("?#\\") != raw.npos)
		throw AppError(400, "lanUrl must be an https URL without credentials, query or fragment");
	auto url = u->href();
	while (url.ends_with('/'))
		url.pop_back();
	return url;
}
Json registry(io::Database &db, const std::string &action, const Json &p, const std::string &user) {
	auto columns = "lan_id,place_id,public_key_pem,lan_url,label,status," + cmd::iso("created_at") + "," +
	               cmd::iso("updated_at") + "," + cmd::iso("revoked_at");
	auto view = [](const auto &r) {
		return Json{{"lanId", *r[0]},
		            {"placeId", *r[1]},
		            {"publicKeyPem", *r[2]},
		            {"lanUrl", *r[3]},
		            {"label", cmd::nullable(r[4])},
		            {"status", *r[5]},
		            {"createdAt", *r[6]},
		            {"updatedAt", *r[7]},
		            {"revokedAt", cmd::nullable(r[8])}};
	};
	if (action == "list") {
		auto rows = db.query("SELECT " + columns + " FROM onsite_kiosks ORDER BY place_id,lan_id");
		Json kiosks = Json::array();
		for (auto &r : rows.rows)
			kiosks.push_back(view(r));
		return Json{{"kiosks", kiosks}};
	}
	Json kiosk;
	if (action == "register") {
		auto bad = AppError(400, "Invalid onsite kiosk registration");
		auto field = [&](const char *k, std::size_t max) {
			if (!p.contains(k) || !p.at(k).is_string())
				throw bad;
			auto value = p.at(k).get<std::string>();
			if (std::string_view(k) == "label")
				value = lapilli::text::js_trim(value);
			if (value.empty() || value.find('\0') != value.npos || lapilli::text::to_utf16(value).size() > max)
				throw bad;
			return value;
		};
		if (!p.is_object() || p.size() != (p.contains("label") ? 5u : 4u))
			throw bad;
		auto id = field("lanId", 128), place = field("placeId", 128);
		if (!identifier(id) || !identifier(place))
			throw bad;
		auto pem = normalize_ed25519_public_key(field("publicKeyPem", 4096)), url = lan_url(field("lanUrl", 2048));
		io::PgValue label;
		if (p.contains("label"))
			label = field("label", 128);
		auto rows = db.query("INSERT INTO "
		                     "onsite_kiosks(lan_id,place_id,public_key_pem,lan_url,label) "
		                     "VALUES($1,$2,$3,$4,$5) "
		                     "ON CONFLICT(lan_id) DO UPDATE SET "
		                     "place_id=$2,public_key_pem=$3,lan_url=$4,label=$5,updated_at=now() "
		                     "WHERE onsite_kiosks.status='active' AND onsite_kiosks.revoked_at IS "
		                     "NULL RETURNING " +
		                         columns,
		                     {id, place, pem, url, label});
		if (rows.empty())
			throw AppError(409, "This lanId is revoked. Register the kiosk under a new lanId.");
		kiosk = view(rows.rows.front());
	} else {
		if (!action.starts_with("revoke/"))
			throw AppError(404, "Unknown kiosk action");
		auto id = lapilli::url::decode_uri_component(action.substr(7));
		if (!id)
			throw AppError(400, "Invalid path parameter");
		if (!identifier(*id))
			throw AppError(400, "Invalid lanId");
		auto rows = db.query("UPDATE onsite_kiosks SET "
		                     "status='revoked',revoked_at=coalesce(revoked_at,now()"
		                     "),updated_at=now() WHERE lan_id=$1 RETURNING " +
		                         columns,
		                     {*id});
		if (rows.empty())
			throw AppError(404, "Onsite kiosk not found");
		kiosk = view(rows.rows.front());
	}
	log_auth_event(action == "register" ? "admin.onsite_kiosk.registered" : "admin.onsite_kiosk.revoked",
	               Json{{"userId", user}, {"lanId", kiosk.at("lanId")}, {"placeId", kiosk.at("placeId")}});
	return Json{{"kiosk", kiosk}};
}
} // namespace
std::string normalize_ed25519_public_key(const std::string &pem) {
	auto invalid = AppError(400, "publicKeyPem must be an SPKI PEM public key");
	auto text = lapilli::text::js_trim(pem);
	if (!text.starts_with("-----BEGIN PUBLIC KEY-----") || !text.ends_with("-----END PUBLIC KEY-----") ||
	    text.find("-----END PUBLIC KEY-----") != text.size() - 24 || text.find('\0') != text.npos)
		throw invalid;
	using Buffer = std::unique_ptr<BIO, decltype(&BIO_free)>;
	Buffer input(BIO_new_mem_buf(text.data(), core::openssl_length(text)), BIO_free);
	if (!input)
		throw std::bad_alloc();
	std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(PEM_read_bio_PUBKEY(input.get(), nullptr, nullptr, nullptr),
	                                                        EVP_PKEY_free);
	if (!key)
		throw invalid;
	if (EVP_PKEY_base_id(key.get()) != EVP_PKEY_ED25519)
		throw AppError(400, "publicKeyPem must be an Ed25519 public key");
	Buffer output(BIO_new(BIO_s_mem()), BIO_free);
	if (!output || PEM_write_bio_PUBKEY(output.get(), key.get()) != 1)
		throw std::runtime_error("SPKI");
	char *data = nullptr;
	auto n = BIO_get_mem_data(output.get(), &data);
	if (n <= 0)
		throw std::runtime_error("SPKI");
	return {data, static_cast<std::size_t>(n)};
}
// Require an exact registered audience whenever the project demands onsite MFA.
std::optional<Json> onsite_requirement(const Json &definition) {
	if (!definition.contains("onsite_mfa"))
		return std::nullopt;
	auto &o = definition.at("onsite_mfa");
	auto bad = AppError(503, "Onsite verification is misconfigured for this service");
	if (!o.is_object() || !o.contains("required") || !o.at("required").is_boolean())
		throw bad;
	if (o.at("required") == false)
		return std::nullopt;
	if (o.size() != (o.contains("allowed_place_ids") ? 3u : 2u) || !o.contains("min_assurance") ||
	    (o.at("min_assurance") != "medium" && o.at("min_assurance") != "high"))
		throw bad;
	Json places = nullptr;
	if (o.contains("allowed_place_ids")) {
		auto &ids = o.at("allowed_place_ids");
		if (!ids.is_array() || ids.empty())
			throw bad;
		std::set<std::string> ordered;
		for (auto &id : ids) {
			if (!id.is_string() || !identifier(id.get<std::string>()))
				throw bad;
			ordered.insert(id.get<std::string>());
		}
		places = Json::array();
		for (auto &id : ordered)
			places.push_back(id);
	}
	return Json{{"minAssurance", o.at("min_assurance")}, {"allowedPlaceIds", places}};
}
HttpReply kiosk_route(AuthDeps &d, const std::string &action, const std::string &body, const std::string &header,
                      const AuthRequestCtx &ctx) {
	try {
		if (body.size() > (action == "register" ? 8192u : 1024u))
			throw AppError(400, "Request body too large");
		auto p = lapilli::json::try_parse(body.empty() ? "{}" : body);
		if (!p)
			throw AppError(400, "Invalid JSON");
		limit_mfa(d.sessions.redis(), "onsite-http:" + core::rate_limit_subject(ctx.ip), 120, 60);
		auto token = core::jwt::extract_bearer(header);
		if (!token)
			throw AppError(401, "Missing bearer token");
		auto user = verify_user_token(d.db, d.config, *token, core::now_ms() / 1000).at("sub").get<std::string>();
		auto state = current_user_state(d.db, user);
		if (state.role != "admin" || state.access_status != "active" || state.effective_access_status != "active")
			throw AppError(403, "Admin role is required");
		return {200, registry(d.db, action, *p, user), {}, {}};
	} catch (const AppError &) {
		throw;
	} catch (...) {
		throw AppError(503, "Onsite verification is temporarily unavailable");
	}
}
namespace {
struct SignedStatement {
	std::string body, signature;
	Json payload;
};
SignedStatement parse_statement(const Json &input) {
	auto invalid = AppError(400, "invalid_format");
	if (input.size() != 1 || !input.contains("attestation") || !input.at("attestation").is_string())
		throw invalid;
	auto token = input.at("attestation").get<std::string>();
	auto dot = token.find('.');
	if (token.size() > 4096 || dot == token.npos || dot == 0 || dot + 1 == token.size())
		throw invalid;
	auto decode = [&](const std::string &s) {
		auto decoded = lapilli::crypto::base64url_decode(s);
		if (!decoded || lapilli::crypto::base64url_encode(*decoded) != s)
			throw invalid;
		return *decoded;
	};
	auto body = token.substr(0, dot), signature = decode(token.substr(dot + 1));
	auto value = lapilli::json::try_parse(decode(body));
	if (!value || !value->is_object())
		throw invalid;
	auto &p = *value;
	for (auto k : {"sub", "placeId", "lanId", "nonce"}) {
		if (!p.contains(k))
			throw invalid;
		auto &v = p.at(k);
		if (std::string_view(k) == "sub" && v.is_null())
			continue;
		if (!v.is_string())
			throw invalid;
		auto &s = v.get_ref<const std::string &>();
		if (s.empty() || s.find('\0') != s.npos || lapilli::text::to_utf16(s).size() > 128)
			throw invalid;
	}
	if (!p.contains("issuedAt") || !core::jwt::is_js_safe_integer(p.at("issuedAt")) || p.at("issuedAt") < 0)
		throw invalid;
	std::size_t count = 5;
	auto choice = [&](const char *k, std::initializer_list<std::string_view> values) {
		if (!p.contains(k))
			return;
		++count;
		for (auto v : values)
			if (p.at(k) == v)
				return;
		throw invalid;
	};
	choice("purpose", {"attendance", "registration", "mfa"});
	choice("method", {"face", "face_passive", "passkey", "staff_override", "session", "password", "lan"});
	choice("assurance", {"high", "medium", "manual", "low", "network"});
	if (p.size() != count)
		throw invalid;
	return {body, signature, p};
}
bool verifies(const SignedStatement &s, const std::string &pem) {
	std::unique_ptr<BIO, decltype(&BIO_free)> input(BIO_new_mem_buf(pem.data(), core::openssl_length(pem)),
	                                                BIO_free);
	if (!input)
		throw std::bad_alloc();
	std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(PEM_read_bio_PUBKEY(input.get(), nullptr, nullptr, nullptr),
	                                                        EVP_PKEY_free);
	std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
	return key && EVP_PKEY_base_id(key.get()) == EVP_PKEY_ED25519 && ctx &&
	       EVP_DigestVerifyInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) == 1 &&
	       EVP_DigestVerify(ctx.get(), core::openssl_bytes(s.signature), s.signature.size(),
	                        core::openssl_bytes(s.body), s.body.size()) == 1;
}
Json start_venue(AuthDeps &d, const AuthRequestCtx &ctx) {
	// 会場の Wi-Fi では大勢が同じ接続元になる。
	d.sessions.check_rate_limit("venue-registration-start:" + core::rate_limit_subject(ctx.ip), 60, 600);
	d.sessions.check_rate_limit("venue-registration-start:wide:" + core::wide_rate_limit_subject(ctx.ip), 300, 600);
	auto rows = d.db.query("SELECT lan_id,place_id,lan_url,label FROM onsite_kiosks WHERE status='active' AND "
	                       "revoked_at IS NULL ORDER BY place_id,lan_id");
	if (rows.empty())
		throw AppError(503, "No venue kiosk is available");
	Json kiosks = Json::array();
	for (auto &r : rows.rows)
		kiosks.push_back(Json{{"lanId", *r[0]}, {"placeId", *r[1]}, {"lanUrl", *r[2]}, {"label", cmd::nullable(r[3])}});
	auto nonce = lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32)), id = random_uuid();
	auto issued = d.db.query("INSERT INTO venue_registration_challenges(id,nonce_hash,expires_at) "
	                         "VALUES($1,$2,now()+interval '5 minutes') RETURNING " +
	                             cmd::iso("expires_at"),
	                         {id, lapilli::crypto::sha256_hex(nonce)});
	return Json{{"challengeId", id}, {"nonce", nonce}, {"expiresAt", *issued.rows.front()[0]}, {"kiosks", kiosks}};
}
Json venue_status(io::Database &db, const std::string &query) {
	auto id = lapilli::url::query_get(lapilli::url::parse_query(query), "challengeId").value_or("");
	if (!is_input_uuid(id))
		throw AppError(400, "challengeId is required");
	auto rows = db.query("SELECT CASE WHEN verified_at IS NULL THEN 'pending' ELSE 'verified' END FROM "
	                     "venue_registration_challenges WHERE id=$1 AND consumed_at IS NULL AND expires_at>now()",
	                     {id});
	return Json{{"state", rows.empty() ? "expired" : *rows.rows.front()[0]}};
}
Json attest(AuthDeps &d, const std::string &header, const Json &input, bool mfa) {
	std::string scope = mfa ? "onsite-mfa:submit" : "venue-registration:submit";
	auto bearer = core::jwt::extract_bearer(header);
	if (!bearer)
		throw AppError(401, "Missing bearer token");
	auto project = verify_project_token_claims(d.config, *bearer, core::now_ms() / 1000);
	if (!project)
		throw AppError(401, "Invalid or expired token");
	std::string lan, place, user;
	d.db.transaction([&](io::Database &tx) {
		auto rows =
		    tx.query("SELECT schema_definition FROM managed_projects WHERE client_id=$1 AND key=$2 AND is_active AND "
		             "credential_generation=$3 FOR SHARE",
		             {project->client_id, project->project_key, std::to_string(project->credential_generation)});
		if (rows.empty())
			throw AppError(401, "Project credential is inactive or rotated");
		auto scopes = declared_service_scopes(rows.rows.front()[0]);
		if (std::find(scopes.begin(), scopes.end(), scope) == scopes.end())
			throw AppError(403, "Scope " + scope + " is required");
		auto statement = parse_statement(input);
		auto &p = statement.payload;
		lan = p.at("lanId").get<std::string>();
		auto kiosks = tx.query(
		    "SELECT place_id,public_key_pem,status,revoked_at FROM onsite_kiosks WHERE lan_id=$1 FOR SHARE", {lan});
		if (kiosks.empty())
			throw AppError(401, "unknown_kiosk");
		auto &r = kiosks.rows.front();
		if (r[2] != "active" || r[3])
			throw AppError(401, "revoked_kiosk");
		if (!verifies(statement, *r[1]))
			throw AppError(401, "invalid_signature");
		if (!p.contains("purpose") || p.at("purpose") != (mfa ? "mfa" : "registration"))
			throw AppError(403, "purpose_mismatch");
		if (mfa) {
			place = *r[0];
			commit_onsite(tx, d.sessions.redis(), p, place);
			user = p.at("sub").get<std::string>();
			return;
		}
		auto nonce = lapilli::crypto::sha256_hex(p.at("nonce").get<std::string>());
		auto challenge = tx.query("SELECT id,verified_at,consumed_at FROM venue_registration_challenges WHERE "
		                          "nonce_hash=$1 AND expires_at>clock_timestamp() FOR UPDATE",
		                          {nonce});
		if (challenge.empty())
			throw AppError(404, "nonce_unknown");
		auto &c = challenge.rows.front();
		if (c[1] || c[2])
			throw AppError(409, "nonce_used");
		if (!p.at("sub").is_null())
			throw AppError(403, "subject_mismatch");
		if (std::abs(core::now_ms() - p.at("issuedAt").get<std::int64_t>()) > 120000)
			throw AppError(400, "stale");
		if (!p.contains("method") || p.at("method") != "lan" || !p.contains("assurance") ||
		    p.at("assurance") != "network")
			throw AppError(403, "assurance_insufficient");
		place = *r[0];
		if (p.at("placeId") != place)
			throw AppError(403, "place_not_allowed");
		if (!is_input_uuid(place) || place[14] < '1' || place[14] > '8' ||
		    tx.query("SELECT id FROM organizations WHERE id=$1 FOR SHARE", {place}).empty())
			throw AppError(403, "organization_unknown");
		auto updated = tx.query(
		    "UPDATE venue_registration_challenges SET verified_at=clock_timestamp(),lan_id=$2,place_id=$3 WHERE id=$1 "
		    "AND verified_at IS NULL AND consumed_at IS NULL AND expires_at>clock_timestamp() RETURNING id",
		    {c[0], lan, place});
		if (updated.empty())
			throw AppError(409, "nonce_used");
	});
	if (mfa)
		log_auth_event("user.mfa.onsite.accepted", Json{{"provider", "onsite"},
		                                                {"submitter", project->project_key},
		                                                {"userId", user},
		                                                {"placeId", place},
		                                                {"lanId", lan}});
	else
		log_auth_event(
		    "user.venue_registration.verified",
		    Json{{"provider", "onsite"}, {"submitter", project->project_key}, {"placeId", place}, {"lanId", lan}});
	return Json{{"accepted", true}};
}
} // namespace
void purge_venue_challenges(io::Database &db) {
	db.query("DELETE FROM venue_registration_challenges WHERE expires_at < now()-interval '24 hours'");
}
HttpReply venue_route(AuthDeps &d, const std::string &action, const std::string &body, const std::string &header,
                      const AuthRequestCtx &ctx) {
	try {
		if (body.size() > 8192)
			throw AppError(400, "Request body too large");
		auto p = lapilli::json::try_parse(body.empty() ? "{}" : body);
		if (!p)
			throw AppError(400, "Invalid JSON");
		if (action == "mfa") {
			limit_mfa(d.sessions.redis(), "onsite-http:" + core::rate_limit_subject(ctx.ip), 120, 60);
			return {200, attest(d, header, *p, true), {}, {}};
		}
		d.sessions.check_rate_limit("venue-registration-http:" + core::rate_limit_subject(ctx.ip), 120, 60);
		if (action == "start")
			return {200, start_venue(d, ctx), {}, {}};
		if (action == "status")
			return {200, venue_status(d.db, ctx.query), {}, {}};
		if (action == "attestations")
			return {200, attest(d, header, *p, false), {}, {}};
		throw AppError(404, "Unknown venue action");
	} catch (const AppError &) {
		throw;
	} catch (...) {
		throw AppError(503, action == "mfa" ? "Onsite verification is temporarily unavailable"
		                                    : "Venue check is temporarily unavailable");
	}
}
} // namespace cr::app

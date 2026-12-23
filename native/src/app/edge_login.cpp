#include "app/edge_login.hpp"

#include <algorithm>
#include <iostream>
#include <regex>

#include "app/auth_code.hpp"
#include "app/command_util.hpp"
#include "app/consent_flow.hpp"
#include "app/enterprise_policy.hpp"
#include "app/federation.hpp"
#include "core/rs256.hpp"
#include "core/time.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"

namespace cr::app::edge {

namespace {

constexpr std::int64_t clock_tolerance = 60;
constexpr std::int64_t identity_ttl_seconds = 600;
constexpr std::size_t max_cookie_bytes = 16 * 1024;

std::string normalize_email(const std::string& email) { return lapilli::text::ascii_lower(lapilli::text::js_trim(email)); }

std::string text(const Json& object, const char* key) {
	const Json* value = cmd::field(object, key);
	return value != nullptr && value->is_string() ? value->get<std::string>() : std::string();
}

std::optional<std::string> trimmed(const Json& object, const char* key) {
	auto value = lapilli::text::js_trim(text(object, key));
	return value.empty() ? std::nullopt : std::optional(std::move(value));
}

Json verified_payload(External& external, const Binding& binding, const std::string& assertion, std::int64_t now_ms) {
	const auto kid = core::rs256::key_id(assertion);
	if (!kid) throw Rejected("malformed");
	const auto key = external.edge_keys.get(external.fetch, binding.team_domain, *kid, now_ms);
	if (!key) throw Rejected("signature");
	try {
		return core::rs256::verify(assertion, *key, now_ms / 1000, clock_tolerance);
	} catch (const core::jwt::JwtError& error) {
		switch (error.kind()) {
		case core::jwt::JwtErrorKind::expired:
		case core::jwt::JwtErrorKind::not_before: throw Rejected("expired");
		case core::jwt::JwtErrorKind::malformed: throw Rejected("malformed");
		default: throw Rejected("signature");
		}
	}
}

bool audience_allowed(const Binding& binding, const Json& payload) {
	const Json* aud = cmd::field(payload, "aud");
	const auto allowed = [&](const Json& value) {
		return value.is_string() && std::find(binding.aud_tags.begin(), binding.aud_tags.end(),
		                                      normalize_email(value.get<std::string>())) != binding.aud_tags.end();
	};
	return aud != nullptr && (aud->is_array() ? std::any_of(aud->begin(), aud->end(), allowed) : allowed(*aud));
}

// ── get-identity ────────────────────────────────────────────

/** cookie の値として安全な文字だけか (RFC 6265 の cookie-octet)。別の cookie を差し込ませない。 */
bool safe_cookie(const std::string& value) {
	return !value.empty() && value.size() <= max_cookie_bytes && std::all_of(value.begin(), value.end(), [](unsigned char c) {
		return c > 0x20 && c < 0x7f && c != '"' && c != ',' && c != ';' && c != '\\';
	});
}

/** 使う項目だけを決まった形にする。raw は CF の応答か、前に自分 (か Node 版) が置いた記録。 */
Json identity_record(const Json& raw, const Json& idp_type, const char* uuid_key) {
	const auto text_or_null = [](const Json* value) { return value != nullptr && value->is_string() ? *value : Json(nullptr); };
	Json out = Json::object();
	out["email"] = text_or_null(cmd::field(raw, "email"));
	const auto name = trimmed(raw, "name");
	out["name"] = cmd::nullable(name);
	out["userUuid"] = text_or_null(cmd::field(raw, uuid_key));
	out["idpType"] = text_or_null(&idp_type);
	out["groups"] = Json::array();
	if (const Json* groups = cmd::field(raw, "groups"); groups != nullptr && groups->is_array()) {
		for (const auto& group : *groups) {
			const Json *id = cmd::field(group, "id"), *label = cmd::field(group, "name");
			const bool has_id = id != nullptr && id->is_string(), has_label = label != nullptr && label->is_string();
			if (!has_id && !has_label) continue;
			out["groups"].push_back(Json{{"id", has_id ? *id : *label}, {"name", has_label ? *label : *id}});
		}
	}
	out["amr"] = Json::array();
	if (const Json* amr = cmd::field(raw, "amr"); amr != nullptr && amr->is_array()) {
		for (const auto& method : *amr) {
			if (method.is_string()) out["amr"].push_back(method);
		}
	}
	return out;
}

Json member(const Json& object, const char* key) {
	const Json* value = cmd::field(object, key);
	return value != nullptr ? *value : Json(nullptr);
}

// ── 利用者の解決 ────────────────────────────────────────────

struct Resolver {
	io::Database& db;
	const Binding& binding;
	const Claims& claims;
	const Json& identity; // fetch_identity の結果 (無ければ null)

	/** 対応する利用者の id。作ってよい設定のときだけ新しく作る。 */
	std::string resolve() {
		// 同じ人の初回が同時に 2 本届いても、アカウントを 2 つ作らない。
		db.query("SELECT pg_advisory_xact_lock(hashtextextended($1,0))", {"edge-identity:" + binding.team_domain + ":" + claims.email});
		if (claims.idp_subject) {
			if (const auto row = find("idp_subject", *claims.idp_subject)) {
				follow_email(row->user, row->email);
				touch(row->id);
				return row->user;
			}
		}
		// IdP の移行などで subject が変わっていても、メールで追う。
		if (const auto row = find("email", claims.email)) {
			touch(row->id);
			apply_name(row->user);
			return row->user;
		}
		// 他の登録経路のメールは大文字を含み得るので、DB の側も小文字にして比べる。
		const auto existing = db.query("SELECT id FROM users WHERE lower(email)=$1 LIMIT 1", {claims.email});
		if (!existing.empty()) {
			if (binding.provisioning == "invite_only") throw Rejected("not_provisioned");
			return link(*existing.rows[0][0]);
		}
		if (binding.provisioning != "auto") throw Rejected("not_provisioned");
		return link(provision());
	}

private:
	struct Row {
		std::string id, user, email;
	};

	std::optional<Row> find(const std::string& column, const std::string& value) {
		const auto rows = db.query("SELECT id,user_id,email FROM edge_identities WHERE provider=$1 AND team_domain=$2 AND " + column +
		                               "=$3 LIMIT 1", {binding.provider, binding.team_domain, value});
		if (rows.empty()) return std::nullopt;
		return Row{*rows.rows[0][0], *rows.rows[0][1], *rows.rows[0][2]};
	}

	void follow_email(const std::string& user, const std::string& known) {
		if (known != claims.email) {
			if (!db.query("SELECT id FROM users WHERE lower(email)=$1 AND id<>$2 LIMIT 1", {claims.email, user}).empty()) {
				throw Rejected("email_conflict");
			}
			db.query("UPDATE users SET email=$1,updated_at=now() WHERE id=$2", {claims.email, user});
		}
		apply_name(user);
	}

	/** 本人が決めた表示名 (display_name_source = 'user') は上書きしない。 */
	void apply_name(const std::string& user) {
		const auto name = trimmed(identity, "name");
		if (!name && !claims.custom_name) return;
		db.query("UPDATE users SET display_name=$1,display_name_source='idp',updated_at=now() WHERE id=$2 AND display_name_source<>'user'",
		         {name ? *name : *claims.custom_name, user});
	}

	/** $1〜$7: email, idp_subject, cf_sub, cf_user_uuid, idp_type, idp_name, groups。グループは取れなければ空にする (前回の値を残さない)。 */
	io::PgParams facts() const {
		const auto value = [&](const char* key) -> io::PgValue {
			const Json* found = cmd::field(identity, key);
			return found != nullptr && found->is_string() ? io::PgValue(found->get<std::string>()) : std::nullopt;
		};
		return {claims.email, claims.idp_subject, claims.cf_sub, value("userUuid"), value("idpType"), value("name"),
		        lapilli::json::stringify(identity.is_object() ? identity.at("groups") : Json::array())};
	}

	void touch(const std::string& id) {
		auto params = facts();
		params.emplace_back(id);
		db.query("UPDATE edge_identities SET email=$1,idp_subject=COALESCE($2,idp_subject),cf_sub=$3,cf_user_uuid=$4,idp_type=$5,"
		         "idp_name=$6,groups=$7::jsonb,last_seen_at=now() WHERE id=$8", params);
	}

	std::string link(const std::string& user) {
		auto params = facts();
		params.insert(params.end(), {binding.provider, binding.team_domain, user});
		db.query("INSERT INTO edge_identities(id,email,idp_subject,cf_sub,cf_user_uuid,idp_type,idp_name,groups,provider,team_domain,"
		         "user_id,last_seen_at) VALUES(gen_random_uuid(),$1,$2,$3,$4,$5,$6,$7::jsonb,$8,$9,$10,now())", params);
		apply_name(user);
		return user;
	}

	std::string provision() {
		const std::string local = claims.email.substr(0, claims.email.rfind('@'));
		std::string seed;
		for (const char c : local) {
			const auto u = static_cast<unsigned char>(c);
			if ((u < 0x80 && std::isalnum(u) != 0) || c == '.' || c == '_' || c == '-') seed += c;
		}
		if (seed.empty()) seed = "user";
		std::string login = seed + "-" + random_uuid().substr(0, 8);
		for (int suffix = 0; suffix < 100; ++suffix) {
			const std::string candidate = suffix == 0 ? seed : seed + std::to_string(suffix);
			if (db.query("SELECT id FROM users WHERE login=$1 LIMIT 1", {candidate}).empty()) {
				login = candidate;
				break;
			}
		}
		const std::string user = random_uuid();
		// 氏名が取れるかは CF / IdP の設定次第なので、まず @ の前を仮の名前にする。
		db.query("INSERT INTO users(id,login,display_name,display_name_source,email,role) VALUES($1,$2,$3,'provisional',$4,$5)",
		         {user, login, local, claims.email, binding.default_role});
		return user;
	}
};

// ── ログイン ────────────────────────────────────────────────

/** resolveAuthCodeBinding (project WS): 宛先が自分の project の登録済みの origin で、S256 の challenge があること。 */
Json code_binding(ProjectCommandContext& ctx, const Json& p) {
	const Json* challenge = cmd::field(p, "code_challenge");
	if (challenge == nullptr || !is_pkce_s256_challenge(*challenge)) throw AppError(400, "S256 code_challenge is required");
	const auto target = text(p, "target"), client = text(p, "client_id");
	if (client.empty() || target.empty()) throw AppError(400, "client_id and target are required");
	const auto project = project_composite_target(ctx.db, ctx.config, client, target);
	const auto url = lapilli::url::parse(target);
	if (project.key != ctx.project_key || !url) throw AppError(401, "Invalid Composite destination");
	registered_hub_url(project.schema_definition, project.key, ctx.config.is_development);
	// 会場端末向けのコードは、この入口では発行しない。
	if (const Json* audience = cmd::field(p, "code_audience"); audience != nullptr && *audience != "service") {
		throw AppError(400, "Invalid authorization code audience");
	}
	return Json{{"audience", "service"}, {"projectKey", project.key}, {"origin", url->origin()}, {"codeChallenge", *challenge}};
}

/** 同意のあとに戻す先。return_to が登録済みの origin の外なら、戻す先なしにする (Node 版と同じ)。 */
Json continuation(const Json& binding, const std::string& return_to) {
	const auto origin = binding.at("origin").get<std::string>();
	if (return_to.empty()) return Json{{"kind", "redirect"}, {"url", origin + "/"}};
	const auto url = lapilli::url::parse(return_to);
	if (!url || !url->username.empty() || !url->password.empty() || url->origin() != origin) return Json{{"kind", "none"}};
	return Json{{"kind", "redirect"}, {"url", return_to}};
}

Json login(ProjectCommandContext& ctx, const Json& binding_json, const Json& p) {
	if (ctx.external == nullptr) throw Rejected("internal");
	const auto binding = active_binding(ctx.db, ctx.project_key);
	if (!binding) throw Rejected("no_binding");
	// まだ作っていない確認を求める設定を、弱い既定の流れで通さない。
	if (binding->require_device_check) throw Rejected("device_check_required");
	if (!binding->admin_groups.empty()) throw Rejected("role_mapping_unsupported");

	const auto claims = verify_assertion(*ctx.external, *binding, text(p, "assertion"), core::now_ms());
	SessionStore sessions(ctx.redis, ctx.db, ctx.config);
	try {
		// Redis のキー名にメールや subject を残さない。
		sessions.check_rate_limit("edge_assertion:" + binding->project_key + ":" +
		                              lapilli::crypto::sha256_hex(claims.idp_subject.value_or(claims.email)), 30, 300);
	} catch (const std::exception&) {
		throw Rejected("rate_limited"); // 数えられないときも通さない
	}
	const auto cookie = text(p, "cfAuthorization");
	const Json identity = binding->fetch_identity && !cookie.empty()
	                          ? fetch_identity(*ctx.external, ctx.redis, binding->team_domain, claims.identity_nonce, cookie)
	                          : Json(nullptr);
	if (const auto email = text(identity, "email"); !email.empty() && normalize_email(email) != claims.email) {
		throw Rejected("identity_mismatch");
	}

	std::string user;
	ctx.db.transaction([&](io::Database& tx) { user = Resolver{tx, *binding, claims, identity}.resolve(); });
	ctx.db.query("UPDATE users SET last_login_at=now(),updated_at=now() WHERE id=$1", {user});

	const auto state = current_user_state(ctx.db, user);
	const auto owner = require_service_access(ctx.db, user).subject;
	const auto account = load_service_identity(ctx.db, user);
	if (!account) throw Rejected("not_provisioned");
	const Json actor{{"userId", user}, {"displayName", account->display_name}, {"email", cmd::nullable(account->email)},
	                 {"role", state.role}, {"authEpoch", state.auth_epoch}};
	const Json subject{{"sub", user}, {"role", state.role}, {"mfaRevision", state.mfa_revision}, {"authEpoch", state.auth_epoch}};
	AuthDeps deps{ctx.db, sessions, ctx.config, &ctx.projects};
	// 同意のあとは authCode を渡さずに戻す。Hub が assertion を送り直し、グループと一緒に受け取る。
	if (auto blocked = service_consent_gate(deps, actor, binding_json, "service", continuation(binding_json, text(p, "returnTo")), false)) {
		return *blocked;
	}
	assert_user_session_current(ctx.db, ctx.config, subject);
	const auto code = issue_auth_code(ctx.redis, binding_json, subject);
	ensure_user_project_row(ctx.db, ctx.project_key, owner);
	return Json{{"authCode", code}, {"groups", identity.is_object() ? identity.at("groups") : Json::array()}};
}

} // namespace

Claims verify_assertion(External& external, const Binding& binding, const std::string& assertion, std::int64_t now_ms) {
	const Json payload = verified_payload(external, binding, assertion, now_ms);
	if (text(payload, "iss") != "https://" + binding.team_domain) throw Rejected("issuer");
	if (!audience_allowed(binding, payload)) throw Rejected("aud");
	// サービストークン (機械同士) は人ではない。
	Claims claims;
	claims.cf_sub = lapilli::text::js_trim(text(payload, "sub"));
	if (claims.cf_sub.empty() || trimmed(payload, "common_name")) throw Rejected("service_token");
	claims.email = normalize_email(text(payload, "email"));
	const auto at = claims.email.find('@');
	if (at == std::string::npos || at == 0 || at + 1 == claims.email.size() || claims.email.rfind('@') != at) throw Rejected("no_email");
	if (const Json* custom = cmd::field(payload, "custom"); custom != nullptr && custom->is_object()) {
		if (binding.subject_claim) claims.idp_subject = trimmed(*custom, binding.subject_claim->c_str());
		claims.custom_name = trimmed(*custom, "name");
	}
	if (const Json* nonce = cmd::field(payload, "identity_nonce"); nonce != nullptr && nonce->is_string()) {
		claims.identity_nonce = nonce->get<std::string>();
	}
	const auto domain = claims.email.substr(at + 1);
	if (std::find(binding.allowed_email_domains.begin(), binding.allowed_email_domains.end(), domain) == binding.allowed_email_domains.end()) {
		throw Rejected("domain");
	}
	return claims;
}

Json fetch_identity(External& external, io::Redis& redis, const std::string& team_domain, const std::optional<std::string>& nonce,
                    const std::string& cf_authorization) {
	if (!safe_cookie(cf_authorization)) return nullptr;
	const std::string key = nonce && !nonce->empty() ? "edge:identity:" + team_domain + ":" + *nonce : std::string();
	if (!key.empty()) {
		const auto cached = redis.get(key);
		const auto record = cached ? lapilli::json::try_parse(*cached) : std::nullopt;
		if (record && record->is_object()) return identity_record(*record, member(*record, "idpType"), "userUuid");
	}
	Json identity;
	try {
		OutboundRequest request;
		request.url = "https://" + team_domain + "/cdn-cgi/access/get-identity";
		request.headers = {{"Accept", "application/json"}, {"Cookie", "CF_Authorization=" + cf_authorization}};
		const auto response = external.fetch(request);
		const auto body = response.ok() ? response.json() : std::nullopt;
		if (!body || !body->is_object()) return nullptr;
		identity = identity_record(*body, member(member(*body, "idp"), "type"), "user_uuid");
	} catch (const std::exception&) {
		return nullptr;
	}
	if (!key.empty()) redis.set_ex(key, lapilli::json::stringify(identity), identity_ttl_seconds);
	return identity;
}

Json project_login(ProjectCommandContext& ctx, const Json& payload) {
	if (enterprise::find_connection(ctx.db, ctx.project_key)) throw AppError(403, "Use enterprise.login for this application");
	if (text(payload, "assertion").empty()) throw AppError(400, "Missing or invalid field: assertion");
	const Json binding = code_binding(ctx, payload);
	try {
		return login(ctx, binding, payload);
	} catch (const Rejected& rejected) {
		throw AppError(401, std::string("edge_assertion_rejected: ") + rejected.what());
	} catch (const std::exception& error) {
		// project WS のエラーは文言がそのまま返るので、内側の失敗は種類だけを記録する。
		const char* kind = dynamic_cast<const io::DbError*>(&error) != nullptr      ? "database"
		                   : dynamic_cast<const io::RedisError*>(&error) != nullptr ? "redis"
		                   : dynamic_cast<const AppError*>(&error) != nullptr       ? error.what()
		                                                                            : "internal";
		std::cerr << (std::string("[edge_assertion] unexpected failure: ") + kind + "\n") << std::flush;
		throw AppError(401, "edge_assertion_rejected: internal");
	}
}

} // namespace cr::app::edge

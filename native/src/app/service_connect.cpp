// Domain: service-connect
// @spec サービスの自動接続
#include "app/service_connect.hpp"

#include <algorithm>
#include <array>

#include "app/auth_code.hpp"
#include "app/command_util.hpp"
#include "app/project_schema.hpp"
#include "core/integer.hpp"
#include "core/time.hpp"
#include "core/jwt.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/url.hpp"

namespace cr::app::connect {

namespace {

constexpr std::int64_t code_ttl_seconds = 60;
constexpr std::int64_t session_ttl_seconds = 12LL * 60 * 60;
constexpr std::size_t secret_bytes = 32, secret_length = 43;
constexpr std::string_view code_prefix = "scc_", session_prefix = "cop_";

constexpr std::array kinds{Kind{"concordia", "Concordia", "concordia"}};

std::string text(const Json& object, const char* key) {
	const Json* value = cmd::field(object, key);
	return value != nullptr && value->is_string() ? value->get<std::string>() : std::string();
}

Revoked changed() { return Revoked("Operator authorization changed"); }

std::int64_t timestamp(const Json& object, const char* key) {
	const auto* field = cmd::field(object, key);
	if (!field || !field->is_number_integer() || *field <= 0 || *field > 9007199254740991LL) throw changed();
	return field->get<std::int64_t>();
}

std::string new_secret(std::string_view prefix) {
	return std::string(prefix) + lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(secret_bytes));
}

/** 値そのものは Redis に置かず、hash を鍵にする。形が違えば nullopt。 */
std::optional<std::string> store_key(std::string_view place, std::string_view prefix, const std::string& secret) {
	if (secret.size() != prefix.size() + secret_length || !secret.starts_with(prefix)) return std::nullopt;
	if (const auto raw = lapilli::crypto::base64url_decode(secret.substr(prefix.size())); !raw || raw->size() != secret_bytes) return std::nullopt;
	return std::string(place) + lapilli::crypto::sha256_hex(secret);
}

// 照会は最初の SQL のスナップショットで判定。変更済みの行を待った場合は再試行せず拒否する。
// 書込みは同じ tx のまま、検証した行のロックを COMMIT まで保持する。
template<class Work>
void snapshot(io::Database& db, Work work) {
	try {
		db.transaction([&](io::Database& tx) {
			tx.exec_script("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ");
			work(tx);
		});
	} catch (const io::DbError& e) {
		if (e.sqlstate() == "40001" || e.sqlstate() == "40P01") throw AppError(409, "Authorization changed concurrently");
		throw;
	}
}

void check_time(const Json& record, bool code) {
	const auto now = core::now_ms() / 1000;
	if (timestamp(record, "expiresAt") <= now || (code && timestamp(record, "codeExpiresAt") <= now)) throw changed();
}

// ── 人の今の状態 ──

/** 番号とセッションに書く、発行したときの本人の状態。 */
Json person_facts(io::Database& db, const std::string& user_id) {
	const auto state = current_user_state(db, user_id);
	if (state.role != "admin" || state.effective_access_status != "active") throw AppError(403, "System admin required");
	const auto row = db.query("SELECT access_revision,xmin::text FROM users WHERE id=$1 FOR SHARE", {user_id});
	if (row.empty()) throw changed();
	std::string primary;
	if (state.federation_subject) {
		const auto rows = db.query("SELECT p.id,p.access_revision,p.auth_epoch,p.xmin::text,f.xmin::text,m.xmin::text "
		                           "FROM account_federation_members m JOIN account_federations f ON f.id=m.federation_id "
		                           "JOIN users p ON p.id=f.primary_user_id WHERE m.user_id=$1 FOR SHARE OF m,f,p", {user_id});
		if (rows.size() != 1) throw changed();
		for (const auto& part : rows.rows[0]) primary += "/" + *part;
	}
	return Json{{"accountVersion", lapilli::crypto::sha256_hex(*row.rows[0][1] + primary)}, {"userId", state.sub}, {"authEpoch", state.auth_epoch}, {"mfaRevision", state.mfa_revision},
	            {"accessRevision", *row.rows[0][0]}, {"account", state.federation_subject.value_or("")}};
}

// ── 登録 ──

struct Registration {
	std::string key, client_id, connected_host, tenant, revision;
	bool active = false;
	std::int64_t generation = 0;
};

std::optional<Registration> find_registration(io::Database& db, const std::string& key, bool writing = false) {
	const std::string sql = "SELECT client_id, coalesce(schema_definition->>'connected_host',''), is_active, credential_generation, "
	                           "coalesce(schema_definition->>'operator_tenant',''), xmin::text FROM managed_projects WHERE key = $1";
	const auto rows = db.query(sql + (writing ? " FOR UPDATE" : " FOR SHARE"), {key});
	if (rows.empty()) return std::nullopt;
	const auto& row = rows.rows[0];
	return Registration{key, *row[0], *row[1], *row[4], *row[5], row[2] == "t", core::require_integer<std::int64_t>(*row[3])};
}

// Credential changes require an independently provisioned Cr owner and destination.
Json registration_owner(const Config& config, const std::string& user, const std::string& host) {
	const auto& pin = config.connect_owner;
	if (!pin || pin->issuer != config.oidc_issuer || pin->user != user || pin->host != host)
		throw AppError(403, "Registration requires the designated Concordia owner");
	return Json{{"issuer", pin->issuer}, {"userId", pin->user}, {"tenant", pin->tenant}, {"host", pin->host}};
}

void require_owner_account(io::Database& tx, const std::string& user) {
	const auto rows = tx.query(
	    "SELECT 1 FROM users u WHERE u.id=$1 AND u.role='admin' AND u.access_status='active' AND NOT EXISTS "
	    "(SELECT 1 FROM account_federation_members m JOIN account_federations f ON f.id=m.federation_id "
	    "WHERE m.user_id=u.id AND f.primary_user_id<>u.id) FOR SHARE OF u", {user});
	if (rows.empty()) throw AppError(403, "Registration requires the designated Concordia owner");
}

void require_pinned_registration(const std::optional<Registration>& found, const Config::ConnectOwner& pin) {
	if (found && (found->connected_host != pin.host || found->tenant != pin.tenant))
		throw AppError(403, "Registration does not match the configured Concordia owner target");
}

/** 生きている登録が、別の使い方で先に取られた鍵ではないこと。 */
void require_same_host(const Registration& found, const std::string& host) {
	if (found.active && found.connected_host != host) throw AppError(409, "The project key for this service is used by another registration", "service_connect_taken");
}

// HTTP と WS の検証済みの値だけを持ち越す。本人 token や要求本文は保存しない。
void bind_source(CommandContext& ctx, Json& record) {
	std::optional<RedisSession> ws;
	if (!ctx.verified_claims) {
		ws = ctx.sessions.get_session(ctx.session_id);
		if (!ws || ws->user_id != ctx.user_id) throw changed();
	}
	const auto& claims = ws ? ws->authorization : *ctx.verified_claims;
	Json source = Json::object();
	for (const auto* field : {"sub", "role", "tokenType", "iat", "exp", "authEpoch", "mfaRevision", "authentication", "deviceId"})
		if (claims.contains(field)) source[field] = claims.at(field);
	auto until = timestamp(source, "exp");
	if (ws) until = std::min(until, core::parse_iso8601(ws->expires_at).value_or(0) / 1000);
	record["source"] = std::move(source);
	record["authExpiresAt"] = until;
	record["expiresAt"] = std::min(until, core::now_ms() / 1000 + session_ttl_seconds);
}

void check_source(io::Database& db, const Config& config, const Json& record) {
	const auto* source = cmd::field(record, "source");
	const auto user = text(record, "userId");
	if (!is_uuid(user) || !source || !source->is_object() || text(*source, "sub") != user) throw changed();
	try {
		core::jwt::check_user_access_claims(*source);
	} catch (const core::jwt::JwtError&) {
		throw changed();
	}
	const auto facts = person_facts(db, user);
	for (const auto& [name, value] : facts.items())
		if (!record.contains(name) || record.at(name) != value) throw changed();
	for (const auto* field : {"authEpoch", "mfaRevision"})
		if (!source->contains(field) || source->at(field) != facts.at(field)) throw changed();
	const auto* auth = cmd::field(*source, "authentication");
	const auto now = core::now_ms() / 1000;
	const auto until = timestamp(record, "authExpiresAt");
	if (!auth || !auth->is_object() || timestamp(*auth, "authTimeMs") / 1000 != timestamp(*auth, "authTime") ||
	    timestamp(*auth, "authTime") > timestamp(*source, "iat") || timestamp(*source, "iat") > now ||
	    timestamp(*source, "exp") < until || timestamp(record, "expiresAt") > until || timestamp(record, "expiresAt") <= now)
		throw changed();
	if (source->contains("deviceId")) {
		const auto device = text(*source, "deviceId");
		if (!is_uuid(device) || db.query("SELECT d.id FROM device_credentials d JOIN passkeys p ON p.id=d.root_passkey_id "
		                                "WHERE d.id=$1 AND d.user_id=$2 AND d.expires_at>clock_timestamp() "
		                                "FOR SHARE OF d,p", {device, user}).empty()) throw changed();
	}
	assert_user_session_current(db, config, *source);
}

// 発行、引換え、照会で同じ台帳を引く。初回の個人登録だけを明示的に作る。
// xmin は短命な照合用。役割をいったん変えて戻した場合や再加入も別の世代になる。
Json binding(io::Database& db, const Config& config, const Json& record, const std::optional<Registration>& found) {
	check_source(db, config, record);
	const auto issuer = lapilli::url::parse(config.oidc_issuer);
	const auto host = text(record, "host");
	const auto* kind = find_kind(text(record, "service"));
	if (!issuer || issuer->protocol != "https:" || issuer->origin() != config.oidc_issuer || !kind ||
	    !is_connectable(config, host) || project_key(*kind, host) != text(record, "projectKey")) throw changed();
	const auto user = text(record, "userId");
	const std::string tenant = found ? found->tenant : config.connect_owner ? config.connect_owner->tenant : std::string{};
	Json out{{"issuer", config.oidc_issuer}, {"scope", "operator:identity"}, {"tenantKind", "personal"},
	         {"tenantId", user}, {"membershipRole", nullptr}, {"credentialGeneration", found ? found->generation : -1},
	         {"registration", found ? lapilli::crypto::sha256_hex(found->client_id + "/" + found->revision) : ""}};
	if (tenant != "personal") {
		if (!is_uuid(tenant)) throw changed();
		const auto rows = db.query("SELECT m.organization_id, m.role, m.xmin::text, extract(epoch FROM m.joined_at)::text "
		                           "FROM organization_members m JOIN organizations o ON o.id=m.organization_id "
		                           "WHERE m.user_id=$1 AND m.organization_id=$2 FOR SHARE OF m,o", {user, tenant});
		if (rows.empty()) throw changed();
		const auto& member = rows.rows[0];
		if (member[1] != "owner" && member[1] != "admin" && member[1] != "maintainer" && member[1] != "leader" && member[1] != "member") throw changed();
		out["tenantKind"] = "organization";
		out["tenantId"] = *member[0];
		out["membershipRole"] = *member[1];
		out["membership"] = *member[2] + "/" + *member[3];
	}
	return out;
}

void require_binding(const Json& record, const Json& current) {
	if (!record.contains("binding") || record.at("binding") != current) throw changed();
}

// ── 画面からの操作 ──

struct Asked {
	const Kind& kind;
	std::string host, challenge;
};

Asked read_asked(const CommandContext& ctx, const Json& p) {
	const Kind* kind = find_kind(text(p, "service"));
	const auto host = text(p, "host");
	if (kind == nullptr) throw AppError(400, "Unknown service");
	if (!is_connectable(ctx.config, host)) throw AppError(400, "This host cannot be connected");
	return {*kind, host, text(p, "codeChallenge")};
}

Json describe(CommandContext& ctx, const Json& p) {
	const auto asked = read_asked(ctx, p);
	person_facts(ctx.db, ctx.user_id);
	const auto found = find_registration(ctx.db, project_key(asked.kind, asked.host));
	if (found) require_same_host(*found, asked.host);
	const bool registered = found && found->active;
	return Json{{"registered", registered}, {"linked", registered && !text(p, "clientId").empty() && text(p, "clientId") == found->client_id}};
}

/** 番号を出す。登録も鍵の作り直しも、番号が使われるまで起きない。 */
Json issue_code(CommandContext& ctx, const Json& p, const std::string& purpose) {
	const auto asked = read_asked(ctx, p);
	if (!is_pkce_s256_challenge(std::string_view(asked.challenge))) throw AppError(400, "codeChallenge must be a PKCE S256 challenge");
	const auto owner = purpose == "login" ? Json(nullptr) : registration_owner(ctx.config, ctx.user_id, asked.host);
	Json source = Json::object(), record;
	bind_source(ctx, source);
	snapshot(ctx.db, [&](io::Database& tx) {
		record = person_facts(tx, ctx.user_id);
		const auto key = project_key(asked.kind, asked.host);
		const auto found = find_registration(tx, key);
		if (found) require_same_host(*found, asked.host);
		const bool registered = found && found->active;
		if (purpose == "link" && registered) throw AppError(409, "This service is already connected", "service_connect_exists");
		if (purpose == "relink" && !registered) throw AppError(409, "This service is not connected yet", "service_connect_missing");
		if (purpose == "login" && (!registered || found->client_id != text(p, "clientId"))) throw AppError(409, "This service is not connected", "service_connect_missing");
		if (!owner.is_null()) {
			require_pinned_registration(found, *ctx.config.connect_owner);
			require_owner_account(tx, ctx.user_id);
			record["registrationOwner"] = owner;
		}
		record["purpose"] = purpose;
		record["service"] = asked.kind.name;
		record["host"] = asked.host;
		record["projectKey"] = key;
		record["challenge"] = asked.challenge;
		record.update(source);
		record["binding"] = binding(tx, ctx.config, record, found);
	});
	record["codeExpiresAt"] = core::now_ms() / 1000 + code_ttl_seconds;
	check_time(record, true);
	const auto code = new_secret(code_prefix);
	ctx.sessions.redis().set_ex(*store_key("service-connect:", code_prefix, code), lapilli::json::stringify(record), code_ttl_seconds);
	return Json{{"code", code}};
}

/** 番号を使い切る。合わない試みでも、番号は消える。 */
Json take_code(io::Redis& redis, const std::string& code, const std::string& verifier) {
	const auto refuse = [] { return AppError(401, "The connection code is invalid, used or expired", "service_connect_code"); };
	const auto key = store_key("service-connect:", code_prefix, code);
	if (!key) throw refuse();
	const auto raw = redis.getdel(*key);
	if (!raw) throw refuse();
	auto record = lapilli::json::try_parse(*raw);
	if (!record || !record->is_object() || !verify_pkce_s256(verifier, text(*record, "challenge"))) throw refuse();
	check_time(*record, true);
	return std::move(*record);
}

// ── サーバどうしの受け渡し ──

/** 登録するか、鍵を作り直す。鍵の平文はここと、応答にだけある。 */
Json give_credentials(io::Database& tx, AuthDeps& deps, const Json& record) {
	const auto key = text(record, "projectKey"), host = text(record, "host"), user = text(record, "userId");
	const Kind* kind = find_kind(text(record, "service"));
	if (kind == nullptr) throw AppError(400, "Unknown service");
	const auto owner = registration_owner(deps.config, user, host);
	if (!record.contains("registrationOwner") || record.at("registrationOwner") != owner) throw changed();
	if (text(record, "purpose") == "link") tx.exec_script("LOCK TABLE managed_projects IN SHARE ROW EXCLUSIVE MODE");
	const auto found = find_registration(tx, key, true);
	if (found) require_same_host(*found, host);
	if ((found && found->active) != (text(record, "purpose") == "relink")) throw AppError(409, "Registration changed");
	require_pinned_registration(found, *deps.config.connect_owner);
	require_owner_account(tx, user);
	require_binding(record, binding(tx, deps.config, record, found));
	check_time(record, true);
	// Claim the DB reservation only after the genuine owner and project snapshot have been verified.
	const auto& pin = *deps.config.connect_owner;
	const io::PgParams reservation{key, pin.issuer, user, pin.tenant, host};
	tx.query("INSERT INTO concordia_registration_reservation(project_key,issuer,owner_id,tenant,host) "
	         "VALUES($1,$2,$3,$4,$5) ON CONFLICT(singleton) DO NOTHING", reservation);
	if (tx.query("SELECT 1 FROM concordia_registration_reservation WHERE project_key=$1 AND issuer=$2 "
	             "AND owner_id=$3 AND tenant=$4 AND host=$5 FOR SHARE", reservation).empty())
		throw AppError(403, "Concordia reservation does not match the configured owner target");
	check_time(record, true);
	Json issued;
	if (!found || !found->active) {
		const Json definition{{"project", {{"key", key}, {"name", std::string(kind->title) + " (" + host + ")"}, {"description", "ログインのときに自動でつないだサービス"}}},
		                      {"endpoint", {{"url", "https://" + host}}},
		                      {"connected_host", host}, {"operator_tenant", deps.config.connect_owner->tenant}};
		// 同じときに別の要求が先に登録していれば、ここで 409 になる。
		issued = update_schema(tx, deps.sessions.redis(), deps.config, key, definition, {.admin = user, .create = true, .service_connect = true});
	} else if (text(record, "purpose") != "relink") {
		throw AppError(409, "This service is already connected", "service_connect_exists");
	}
	// 止めてあった登録を戻したときと、つなぎ直すときは、前の鍵を使えなくする。
	if (!issued.contains("clientSecret")) issued = rotate_project_secret(tx, key);
	return Json{{"projectKey", key}, {"clientId", issued.at("clientId")}, {"clientSecret", issued.at("clientSecret")}};
}

// ── 管理者のセッション (/ws/project の operator.*) ──

/** 自動接続で登録した、その名前のサービスだけが使える。 */
void require_connected(io::Database& tx, ProjectCommandContext& ctx, const Json& record) {
	const auto found = find_registration(tx, ctx.project_key);
	if (!found || !found->active || found->connected_host.empty() || found->connected_host != text(record, "host"))
		throw AppError(403, "Operator login is only available to a connected service");
	const auto* caller = ctx.verified_project;
	if (!caller || caller->project_key != ctx.project_key || caller->client_id != found->client_id ||
	    caller->credential_generation != found->generation) throw changed();
	require_binding(record, binding(tx, ctx.config, record, found));
	if (caller->exp <= core::now_ms() / 1000) throw changed();
}

Json view(const Json& record) {
	const auto& bound = record.at("binding");
	Json result{{"role", "admin"}, {"authTime", record.at("source").at("authentication").at("authTime")}};
	for (const auto* field : {"userId", "projectKey", "authExpiresAt", "expiresAt", "authEpoch", "mfaRevision"})
		result[field] = record.at(field);
	for (const auto* field : {"issuer", "tenantKind", "tenantId", "membershipRole", "scope", "credentialGeneration"})
		result[field] = bound.at(field);
	result["revocationGeneration"] = lapilli::crypto::sha256_hex(record.dump());
	return result;
}

Json operator_login(ProjectCommandContext& ctx, const Json& p) {
	SessionStore(ctx.redis, ctx.db, ctx.config).check_rate_limit("operator-login:" + ctx.project_key, 60, 60);
	const Json record = take_code(ctx.redis, text(p, "code"), text(p, "codeVerifier"));
	if (text(record, "purpose") != "login" || text(record, "projectKey") != ctx.project_key) throw AppError(401, "The connection code is for another use", "service_connect_code");
	Json session = record;
	session.erase("challenge");
	session.erase("codeExpiresAt");
	session["sessionId"] = random_uuid();
	const auto token = new_secret(session_prefix);
	snapshot(ctx.db, [&](io::Database& tx) {
		require_connected(tx, ctx, record);
		check_time(record, true);
		const auto ttl = timestamp(record, "expiresAt") - core::now_ms() / 1000;
		if (ttl <= 0 || !ctx.redis.set_ex_nx(*store_key("operator-session:", session_prefix, token), lapilli::json::stringify(session), ttl)) throw changed();
	});
	return Json{{"operatorToken", token}, {"session", view(session)}};
}

Json operator_session(ProjectCommandContext& ctx, const Json& p, bool logout = false) {
	const auto refuse = [] { return AppError(401, "Operator session expired or revoked"); };
	const auto key = store_key("operator-session:", session_prefix, text(p, "operatorToken"));
	if (!key) throw refuse();
	const auto raw = ctx.redis.get(*key);
	if (!raw) throw refuse();
	auto record = lapilli::json::try_parse(*raw);
	if (!record || !record->is_object() || text(*record, "projectKey") != ctx.project_key || !is_uuid(text(*record, "sessionId")) || text(*record, "purpose") != "login") throw refuse();
	snapshot(ctx.db, [&](io::Database& tx) {
		require_connected(tx, ctx, *record);
		check_time(*record, false);
		if ((logout ? ctx.redis.getdel(*key) : ctx.redis.get(*key)) != raw) throw refuse();
	});
	return logout ? Json{{"revoked", true}} : view(*record);
}

} // namespace

#ifdef CR_DELEGATION_LAB
// Internal only. The grant ledger retains a digest, never the operator token.
// The same #232 checks hold their locks until the caller's transaction ends.
Json checked_business_operator(io::Database& tx, ProjectCommandContext& ctx, const std::string& digest) {
	const auto key = "operator-session:" + digest;
	const auto raw = ctx.redis.get(key);
	if (!raw) throw changed();
	const auto record = lapilli::json::parse_strict(*raw);
	if (text(record, "projectKey") != ctx.project_key || !is_uuid(text(record, "sessionId")) ||
	    text(record, "purpose") != "login") throw changed();
	require_connected(tx, ctx, record);
	check_time(record, false);
	if (ctx.redis.get(key) != raw) throw changed();
	return view(record);
}
#endif

const Kind* find_kind(std::string_view name) {
	const auto found = std::ranges::find(kinds, name, &Kind::name);
	return found == kinds.end() ? nullptr : &*found;
}

bool is_domain(std::string_view text) {
	if (text.size() > 253 || !text.contains('.')) return false;
	std::size_t label = 0;
	char before = '.';
	for (const char c : text) {
		if (c == '.') {
			if (label == 0 || before == '-') return false;
			label = 0;
		} else {
			const bool letter = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
			if (!letter && (c != '-' || label == 0)) return false;
			if (++label > 63) return false;
		}
		before = c;
	}
	// 数字で終わる名前は IP アドレス。
	return label > 0 && before != '-' && !(before >= '0' && before <= '9');
}

std::string default_domain(std::string_view frontend_url) {
	const auto url = lapilli::url::parse(std::string(frontend_url));
	if (!url || url->protocol != "https:") return {};
	const auto& host = url->hostname;
	const auto dot = host.find('.');
	if (!is_domain(host) || dot == std::string::npos) return {};
	const auto parent = std::string_view(host).substr(dot + 1);
	if (!is_domain(parent)) return {};
	// example.co.jp のように、2 段目までが誰でも取れる名前なら、その下を丸ごと仲間とは見なさない。
	constexpr std::array<std::string_view, 14> shared{"co", "or", "ne", "ac", "go", "ed", "gr", "lg", "ad", "com", "net", "org", "gov", "edu"};
	const auto end = parent.find('.');
	const bool two = parent.find('.', end + 1) == std::string_view::npos;
	if (two && parent.size() - end == 3 && std::ranges::contains(shared, parent.substr(0, end))) return {};
	return std::string(parent);
}

bool is_connectable(const Config& config, std::string_view host) {
	if (config.connect_domain.empty() || !is_domain(host)) return false;
	if (!host.ends_with("." + config.connect_domain)) return false;
	for (const auto& own : {config.frontend_url, config.public_url}) {
		if (const auto url = lapilli::url::parse(own); url && url->hostname == host) return false;
	}
	return true;
}

std::string project_key(const Kind& kind, std::string_view host) {
	return std::string(kind.prefix) + "-" + lapilli::crypto::sha256_hex(std::string(host)).substr(0, 10);
}

std::string return_url(std::string_view host, std::string_view answer) { return "https://" + std::string(host) + "/auth/cernere/callback?" + std::string(answer); }

void register_commands(Dispatcher& d) {
	d.declare_module("service_connect", "Unknown service_connect action", true);
	d.add("service_connect", "describe", describe);
	for (const std::string purpose : {"link", "relink", "login"}) {
		d.add("service_connect", purpose, [purpose](CommandContext& ctx, const Json& p) { return issue_code(ctx, p, purpose); });
	}
}

void register_project_commands(ProjectDispatcher& d) {
	d.add("operator", "login", [](ProjectCommandContext& ctx, const Json& p) {
		Json result = operator_login(ctx, p);
		log_auth_event("operator.session", Json{{"projectKey", ctx.project_key}, {"userId", result.at("session").at("userId")}});
		return result;
	});
	d.add("operator", "verify", [](ProjectCommandContext& ctx, const Json& p) { return operator_session(ctx, p); });
	d.add("operator", "logout", [](ProjectCommandContext& ctx, const Json& p) {
		return operator_session(ctx, p, true);
	});
}

HttpReply about(const AuthDeps& deps) {
	if (deps.config.connect_domain.empty()) throw AppError(404, "Service connection is not available", "service_connect_off");
	const auto screens = lapilli::url::parse(deps.config.frontend_url);
	return {200, Json{{"connectUrl", screens.value().origin() + "/connect"}}, {}, {}};
}

HttpReply redeem(AuthDeps& deps, const Json& body, const AuthRequestCtx& ctx) {
	deps.sessions.check_rate_limit("service-connect:" + ctx.ip.value_or("unknown"), 20, 60);
	const Json record = take_code(deps.sessions.redis(), text(body, "code"), text(body, "codeVerifier"));
	const auto purpose = text(record, "purpose");
	if ((purpose != "link" && purpose != "relink") || text(record, "host") != text(body, "host")) {
		throw AppError(401, "The connection code is for another use", "service_connect_code");
	}
	const auto code = new_secret(code_prefix);
	const auto staging_key = *store_key("service-connect:", code_prefix, code);
	auto& redis = deps.sessions.redis();
	Json given;
	std::int64_t generation = 0;
	bool staged = false;
	// 番号の平文は COMMIT まで渡さない。Redis が拒否した場合も DB の更新を取り消す。
	try {
		snapshot(deps.db, [&](io::Database& tx) {
			given = give_credentials(tx, deps, record);
			// 続けてログインも済ませる。同じ人、同じ PKCE の番号を、その登録のためだけに出す。
			Json next = record;
			next["purpose"] = "login";
			next.erase("registrationOwner");
			const auto found = find_registration(tx, text(record, "projectKey"));
			if (!found || !found->active || found->client_id != text(given, "clientId") || found->connected_host != text(record, "host")) throw changed();
			next["binding"] = binding(tx, deps.config, next, found);
			Json expected = record.at("binding");
			expected["credentialGeneration"] = expected.at("credentialGeneration").get<std::int64_t>() + 1;
			expected["registration"] = next.at("binding").at("registration");
			if (expected != next.at("binding")) throw changed();
			generation = found->generation;
			next["codeExpiresAt"] = core::now_ms() / 1000 + code_ttl_seconds;
			given["loginCode"] = code;
			staged = redis.set_ex_nx(staging_key, lapilli::json::stringify(next), code_ttl_seconds);
			if (!staged) throw changed();
			check_time(record, true);
		});
	} catch (...) {
		if (staged) {
			try { redis.del({staging_key}); } catch (const io::RedisError&) { /* 未交付。TTL で消える。 */ }
		}
		throw;
	}
	if (deps.projects && generation > 0) deps.projects->close_before_generation(text(record, "projectKey"), generation);
	log_auth_event("service_connect." + purpose, Json{{"projectKey", given.at("projectKey")}, {"host", record.at("host")}, {"userId", record.at("userId")}}, &ctx);
	return {200, std::move(given), {}, {}};
}

} // namespace cr::app::connect

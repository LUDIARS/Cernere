// Domain: authentication
// @spec 認証フロー一覧 / 7. Discord account link / unlink
#include "app/oauth_link.hpp"

#include <array>
#include <optional>
#include <stdexcept>

#include "app/google_oidc.hpp"
#include "app/passkey.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"
#include "lapilli/text.hpp"
#include "lapilli/url.hpp"

namespace cr::app::oauth_link {

namespace {

constexpr std::int64_t grant_ttl_seconds = 600;
constexpr std::string_view state_prefix = "link:";
constexpr std::string_view csrf_cookie = "cernere_csrf_state";
constexpr const char* retired_message = "This sign-in method has been retired. Sign in with a passkey.";
constexpr const char* expired_message = "Account link expired; please start linking again";

/** 利用者へそのまま見せてよい、こちらで書いた文言の失敗 (Node 版の plain Error)。 */
struct LinkError : std::runtime_error {
	using std::runtime_error::runtime_error;
};

/** 連携先が別の利用者のもの。 */
struct AlreadyLinked : std::exception {};

/** 事業者で確かめた本人。users のどの列へ入れるかも持つ。 */
struct Profile {
	std::string id;
	std::string label; // Discord の表示名。ほかは空
};

struct ProviderView {
	std::string_view name;
	std::string_view display;
	const char* id_column;
	const char* update; // $1 = 外部の id、$2 = 利用者、$3 = label (Discord だけ)
};
constexpr std::array<ProviderView, 3> providers = {{
    {"github", "GitHub", "github_id", "UPDATE users SET github_id=$1::bigint,updated_at=now() WHERE id=$2"},
    {"google", "Google", "google_id", "UPDATE users SET google_id=$1,google_verified_email=CASE WHEN google_id=$1 THEN google_verified_email END,updated_at=now() WHERE id=$2"},
    {"discord", "Discord", "discord_id", "UPDATE users SET discord_id=$1,discord_username=$3,updated_at=now() WHERE id=$2"},
}};

const ProviderView* find_provider(std::string_view name) {
	for (const auto& provider : providers) {
		if (provider.name == name) return &provider;
	}
	return nullptr;
}

const Config::OAuthClient& client_of(const Config& config, const ProviderView& provider) {
	return provider.name == "github" ? config.github : provider.name == "google" ? config.google : config.discord;
}

std::string cookie(const Config& config, const std::string& value) {
	std::string out = std::string(csrf_cookie) + "=" + lapilli::url::encode_uri_component(value) +
	                  "; Path=/; Max-Age=" + std::to_string(grant_ttl_seconds) + "; SameSite=Lax; HttpOnly";
	if (config.frontend_url.starts_with("https://")) out += "; Secure";
	return out;
}

const std::string cleared_cookie = std::string(csrf_cookie) + "=; Path=/; Max-Age=0";

/** 最初の同名の cookie。読めない escape は無いのと同じ (state の不一致になる)。 */
std::string read_cookie(const std::string& header) {
	for (const auto& part : lapilli::text::split(header, ';')) {
		const auto entry = lapilli::text::js_trim_start(part);
		if (entry.starts_with(csrf_cookie) && entry.size() > csrf_cookie.size() && entry[csrf_cookie.size()] == '=') {
			return lapilli::url::decode_uri_component(entry.substr(csrf_cookie.size() + 1)).value_or("");
		}
	}
	return {};
}

std::string grant_key(const std::string& state) { return "oauthlink:" + state; }

struct Grant {
	std::string user;
	std::optional<std::int64_t> auth_epoch; // Node 版の記録には無い
};

/** 記録を確かめてから一度だけ使う。別の事業者の callback に届いた記録は使わない。 */
std::optional<Grant> take_grant(io::Redis& redis, const std::string& state, std::string_view provider) {
	const auto raw = redis.get(grant_key(state));
	const auto record = raw ? lapilli::json::try_parse(*raw) : std::nullopt;
	if (!record || !record->is_object() || record->value("provider", Json()) != std::string(provider)) return std::nullopt;
	const auto user = record->find("userId");
	if (user == record->end() || !user->is_string() || !is_uuid(user->get_ref<const std::string&>())) return std::nullopt;
	Grant grant{user->get<std::string>(), std::nullopt};
	if (const auto epoch = record->find("authEpoch"); epoch != record->end()) {
		if (!core::jwt::is_js_safe_integer(*epoch)) return std::nullopt;
		grant.auth_epoch = epoch->get<std::int64_t>();
	}
	if (redis.del({grant_key(state)}) != 1) return std::nullopt; // 同時に届いたもう 1 本が先に使った
	return grant;
}

// ── 事業者とのやり取り ──────────────────────────────────────

std::string text(const Json& object, const char* key) {
	const auto it = object.is_object() ? object.find(key) : object.end();
	return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

/** 成功の応答の JSON。通信の失敗・拒否・読めない本文はどれも message にする (相手の応答は出さない)。 */
Json call(External& external, OutboundRequest request, const char* message) {
	request.headers.emplace_back("Accept", "application/json");
	try {
		const auto response = external.fetch(request);
		if (response.ok()) {
			if (auto body = response.json()) return std::move(*body);
		}
	} catch (const std::exception&) {
	}
	throw LinkError(message);
}

Json get_profile(External& external, std::string url, const std::string& token, const char* message) {
	OutboundRequest request;
	request.url = std::move(url);
	request.headers = {{"Authorization", "Bearer " + token}};
	return call(external, std::move(request), message);
}

/** token はヘッダへ入れるので、印字できる文字だけを受ける。 */
std::string access_token(const Json& response, const char* message) {
	auto token = text(response, "access_token");
	if (token.empty() || token.size() > 4096 || token.find_first_not_of(
	    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~+/=") != std::string::npos) {
		throw LinkError(message);
	}
	return token;
}

Profile github_profile(External& external, const Config& config, const std::string& code) {
	OutboundRequest exchange;
	exchange.method = "POST";
	exchange.url = "https://github.com/login/oauth/access_token";
	exchange.headers = {{"Content-Type", "application/json"}};
	exchange.body = lapilli::json::stringify(Json{{"client_id", config.github.client_id},
	                                              {"client_secret", config.github.client_secret},
	                                              {"code", code},
	                                              {"redirect_uri", config.github.redirect_uri}});
	const auto token = access_token(call(external, exchange, "Failed to exchange GitHub authorization code"),
	                                "GitHub did not return an access token");
	const Json user = get_profile(external, "https://api.github.com/user", token, "Failed to fetch GitHub profile");
	const auto nullable_text = [&](const char* key) { return user.contains(key) && (user.at(key).is_null() || user.at(key).is_string()); };
	if (!user.is_object() || !user.contains("id") || !core::jwt::is_js_safe_integer(user.at("id")) || text(user, "login").empty() ||
	    !user.contains("avatar_url") || !user.at("avatar_url").is_string() || !nullable_text("name")) {
		throw LinkError("GitHub returned an invalid user profile");
	}
	return {std::to_string(user.at("id").get<std::int64_t>()), {}};
}

Profile discord_profile(External& external, const Config& config, const std::string& code) {
	OutboundRequest exchange;
	exchange.method = "POST";
	exchange.url = "https://discord.com/api/oauth2/token";
	exchange.headers = {{"Content-Type", "application/x-www-form-urlencoded"}};
	exchange.body = lapilli::url::serialize_query({{"client_id", config.discord.client_id},
	                                               {"client_secret", config.discord.client_secret},
	                                               {"grant_type", "authorization_code"},
	                                               {"code", code},
	                                               {"redirect_uri", config.discord.redirect_uri}});
	const auto token = access_token(call(external, exchange, "Failed to exchange Discord authorization code"),
	                                "Discord did not return an access token");
	const Json user = get_profile(external, "https://discord.com/api/users/@me", token, "Failed to fetch Discord profile");
	const auto id = text(user, "id"), username = text(user, "username");
	if (id.empty() || username.empty()) throw LinkError("Discord returned an invalid user profile");
	const auto global = lapilli::text::js_trim(text(user, "global_name"));
	return {id, global.empty() ? username : global};
}

// ── callback ────────────────────────────────────────────────

/** 他の利用者のものでなければ書く。始めたあとに失効した利用者には書かない。 */
void save_link(AuthDeps& deps, const ProviderView& provider, const Grant& grant, const Profile& profile) {
	try {
		deps.db.transaction([&](io::Database& tx) {
			if (tx.query("SELECT id FROM users WHERE id=$1 FOR UPDATE", {grant.user}).empty()) throw LinkError(expired_message);
			const auto current = current_user_state(tx, grant.user);
			if (grant.auth_epoch && *grant.auth_epoch != current.auth_epoch) throw LinkError(expired_message);
			if (!tx.query("SELECT id FROM users WHERE " + std::string(provider.id_column) + "=$1 AND id<>$2 LIMIT 1", {profile.id, grant.user}).empty()) {
				throw AlreadyLinked();
			}
			io::PgParams params{profile.id, grant.user};
			if (provider.name == "discord") params.emplace_back(profile.label);
			tx.query(provider.update, params);
		});
	} catch (const Revoked&) {
		throw LinkError(expired_message);
	} catch (const io::DbError& error) {
		// 確認と書き込みの間に、同じ外部アカウントを別の利用者が連携した。
		if (error.sqlstate() == "23505") throw AlreadyLinked();
		throw;
	}
}

Redirect callback(AuthDeps& deps, const ProviderView& provider, const AuthRequestCtx& ctx) {
	const auto params = lapilli::url::parse_query(ctx.query);
	const auto code = lapilli::url::query_get(params, "code").value_or("");
	const auto state = lapilli::url::query_get(params, "state").value_or("");
	if (state.empty() || state != read_cookie(ctx.cookie_header)) throw LinkError("Invalid OAuth state");
	if (code.empty()) throw LinkError("Authorization code not provided");
	if (deps.external == nullptr) throw LinkError("Account linking is not available");
	auto& redis = deps.sessions.redis();

	Profile profile;
	if (provider.name == "google") {
		const auto identity = google::complete(*deps.external, redis, deps.config, state, code);
		profile = {identity.sub, {}};
	}
	const auto grant = take_grant(redis, state, provider.name);
	if (!grant) {
		// 期限の切れた連携を、廃止したログインの案内にしない。
		throw LinkError(state.starts_with(state_prefix) ? expired_message
		                : provider.name == "discord"    ? "Discord sign-in is not supported; start from account linking"
		                                                : retired_message);
	}
	if (provider.name == "github") profile = github_profile(*deps.external, deps.config, code);
	if (provider.name == "discord") profile = discord_profile(*deps.external, deps.config, code);

	const std::string name(provider.name);
	try {
		save_link(deps, provider, *grant, profile);
	} catch (const AlreadyLinked&) {
		log_auth_event("user.oauth.failed", Json{{"userId", grant->user}, {"provider", name}, {"linkAttempt", true},
		                                         {"error", name + " account already linked to another user"}}, &ctx);
		const std::string message = "This " + std::string(provider.display) + " account is already linked to another user";
		return {deps.config.frontend_url + (name == "discord" ? "?linkError=discord_already_linked"
		                                                      : "?authError=" + lapilli::url::encode_uri_component(message)),
		        {cleared_cookie}};
	}
	log_auth_event("user.oauth", Json{{"userId", grant->user}, {"provider", name}, {"linked", true}}, &ctx);
	return {deps.config.frontend_url + "?linked=" + name, {cleared_cookie}};
}

Redirect failure(const Config& config, const ProviderView& provider, const std::string& message, const AuthRequestCtx& ctx) {
	log_auth_event("user.oauth.failed", Json{{"provider", std::string(provider.name)}, {"error", message}}, &ctx);
	const std::string text = lapilli::url::encode_uri_component(message);
	if (provider.name == "google") return {config.frontend_url + "/login/google/callback?error=" + text, {cleared_cookie}};
	return {config.frontend_url + "?authError=" + text, {}};
}

struct Route {
	const ProviderView* provider = nullptr;
	bool login = false;
};

Route parse_route(std::string_view path) {
	constexpr std::string_view prefix = "/auth/";
	if (!path.starts_with(prefix)) return {};
	path.remove_prefix(prefix.size());
	const auto slash = path.find('/');
	if (slash == std::string_view::npos) return {};
	const auto* provider = find_provider(path.substr(0, slash));
	const auto action = path.substr(slash + 1);
	// Discord にはログインの経路が無い。
	if (provider == nullptr || (action != "callback" && (action != "login" || provider->name == "discord"))) return {};
	return {provider, action == "login"};
}

} // namespace

HttpReply start(AuthDeps& deps, const Json& body, const std::string& auth_header, const AuthRequestCtx& ctx) {
	const auto token = core::jwt::extract_bearer(auth_header);
	if (!token) throw AppError(401, "Unauthorized: No token provided");
	const auto name = text(body, "provider");
	const auto* provider = find_provider(name);
	if (provider == nullptr) throw AppError(400, "Unsupported OAuth provider");
	const Json claims = verify_user_token(deps.db, deps.config, *token, core::now_ms() / 1000);
	const auto user = claims.at("sub").get<std::string>();
	const auto& client = client_of(deps.config, *provider);
	if (!client.configured() || deps.external == nullptr) throw AppError(503, name + " OAuth is not configured");

	auto& redis = deps.sessions.redis();
	// 資格情報を変える操作なので、パスキーがあるなら操作ごとの確認を求める。
	if (!deps.db.query("SELECT id FROM passkeys WHERE user_id=$1 AND revoked_at IS NULL LIMIT 1", {user}).empty()) {
		consume_action_proof(redis, ctx.action_proof, {user, http_action_binding(*token), "oauth.link", name});
	}
	deps.sessions.check_rate_limit("oauth-link:" + user, 20, 60);

	const std::string state = std::string(state_prefix) + random_uuid();
	Json grant = Json::object();
	grant["userId"] = user;
	grant["provider"] = name;
	grant["authEpoch"] = current_user_state(deps.db, user).auth_epoch;
	redis.set_ex(grant_key(state), lapilli::json::stringify(grant), grant_ttl_seconds);

	std::string url;
	if (name == "google") {
		url = google::start(redis, deps.config, state);
	} else if (name == "github") {
		// 連携に要るのは本人の確認だけ。リポジトリの権限は求めない。
		url = "https://github.com/login/oauth/authorize?" +
		      lapilli::url::serialize_query({{"client_id", client.client_id}, {"redirect_uri", client.redirect_uri},
		                                     {"scope", "read:user"}, {"state", state}});
	} else {
		url = "https://discord.com/api/oauth2/authorize?" +
		      lapilli::url::serialize_query({{"client_id", client.client_id}, {"redirect_uri", client.redirect_uri},
		                                     {"response_type", "code"}, {"scope", "identify"}, {"state", state}});
	}
	return {200, Json{{"authorizationUrl", url}}, {cookie(deps.config, state)}, {}};
}

bool is_route(std::string_view path) { return parse_route(path).provider != nullptr; }

Redirect handle(AuthDeps& deps, std::string_view path, const AuthRequestCtx& ctx) {
	const auto route = parse_route(path);
	const auto& provider = *route.provider;
	const bool google = provider.name == "google";
	try {
		if (route.login) return failure(deps.config, provider, retired_message, ctx);
		return callback(deps, provider, ctx);
	} catch (const LinkError& error) {
		// Google の画面には、本人確認の部品 (AppError) が書いた文言だけを出す (Node 版と同じ)。
		return failure(deps.config, provider, google && error.what() != std::string_view(retired_message) ? "Google sign-in failed; please start again" : error.what(), ctx);
	} catch (const AppError& error) {
		return failure(deps.config, provider, error.what(), ctx);
	} catch (const std::exception&) {
		return failure(deps.config, provider,
		               google ? "Google sign-in failed; please start again" : "Account linking failed; please start again", ctx);
	}
}

} // namespace cr::app::oauth_link

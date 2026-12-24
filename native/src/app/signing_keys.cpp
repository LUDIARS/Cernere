// Domain: authentication
// @implements SPEC-GOOGLE-OIDC-VERIFICATION
// @implements SPEC-ENTERPRISE-ASSERTION
#include "app/signing_keys.hpp"

#include <algorithm>
#include <regex>
#include <stdexcept>

#include "app/user_session.hpp"
#include "core/integer.hpp"
#include "lapilli/text.hpp"

namespace cr::app {

namespace {

constexpr std::int64_t refresh_interval_ms = 60'000;
/** 一度も取れていないときの、次に取りに行くまでの間隔。 */
constexpr std::int64_t first_retry_interval_ms = 10'000;
constexpr std::int64_t edge_ttl_ms = 6LL * 60 * 60 * 1000;

std::string text(const Json& object, const char* key) {
	const auto it = object.find(key);
	return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

bool base64url(const std::string& value, std::size_t min, std::size_t max) {
	return value.size() >= min && value.size() <= max &&
	       value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") == std::string::npos;
}

OutboundResponse fetch_jwks(const Outbound& fetch, std::string url) {
	OutboundRequest request;
	request.url = std::move(url);
	request.headers = {{"Accept", "application/json"}};
	request.max_response_bytes = 256 * 1024;
	auto response = fetch(request);
	if (!response.ok()) throw std::runtime_error("JWKS request failed");
	return response;
}

/** 1 本でも形が違えば全体を捨てる (Google の鍵一式は常に揃っているはず)。 */
KeySet google_keys(const OutboundResponse& response) {
	const auto body = response.json();
	const auto list = body && body->is_object() ? body->find("keys") : Json::const_iterator{};
	if (!body || !body->is_object() || list == body->end() || !list->is_array() || list->empty() || list->size() > 32) {
		throw std::runtime_error("Invalid JWKS");
	}
	KeySet keys;
	for (const auto& entry : *list) {
		if (!entry.is_object()) throw std::runtime_error("Invalid signing key");
		const std::string kid = text(entry, "kid");
		if (text(entry, "kty") != "RSA" || text(entry, "alg") != "RS256" || text(entry, "use") != "sig" || kid.empty() ||
		    lapilli::text::js_length(kid) > 200 || !base64url(text(entry, "n"), 100, 2048) || !base64url(text(entry, "e"), 1, 16) ||
		    !keys.emplace(kid, core::rsa::Key::public_from_jwk(entry)).second) {
			throw std::runtime_error("Invalid signing key");
		}
	}
	return keys;
}

std::int64_t google_ttl_ms(const OutboundResponse& response) {
	const std::string control = response.header("cache-control");
	static const std::regex no_store("\\bno-(?:cache|store)\\b", std::regex::icase);
	static const std::regex max_age("(?:^|,)\\s*max-age=(\\d{1,9})", std::regex::icase);
	if (std::regex_search(control, no_store)) return 0;
	std::smatch match;
	const std::int64_t seconds = std::regex_search(control, match, max_age) ? core::require_integer<std::int64_t>(match[1].str()) : 0;
	const std::string age = lapilli::text::js_trim(response.header("age"));
	const bool numeric = !age.empty() && age.size() <= 9 && age.find_first_not_of("0123456789") == std::string::npos;
	return std::clamp<std::int64_t>(seconds - (numeric ? core::require_integer<std::int64_t>(age) : 0), 0, 3600) * 1000;
}

/** 署名の検証に使えない鍵は飛ばし、残りを使う。 */
KeySet edge_keys(const OutboundResponse& response) {
	const auto body = response.json();
	if (!body || !body->is_object() || !body->contains("keys") || !body->at("keys").is_array()) {
		throw std::runtime_error("JWKS response has no keys array");
	}
	KeySet keys;
	for (const auto& entry : body->at("keys")) {
		if (!entry.is_object() || !entry.contains("kid") || !entry.at("kid").is_string() || text(entry, "kty") != "RSA" ||
		    text(entry, "use") == "enc") {
			continue;
		}
		try {
			keys.insert_or_assign(text(entry, "kid"), core::rsa::Key::public_from_jwk(entry));
		} catch (const core::rsa::RsaError&) {
			// 壊れた鍵が 1 本混ざっていても残りは使う。
		}
	}
	if (keys.empty()) throw std::runtime_error("JWKS response has no usable RSA signing key");
	return keys;
}

} // namespace

std::optional<core::rsa::Key> GoogleSigningKeys::fresh(const std::string& kid, std::int64_t now_ms) {
	const std::lock_guard lock(state_mutex_);
	if (!cached_ || cached_->expires_at <= now_ms) return std::nullopt;
	const auto it = cached_->keys.find(kid);
	return it == cached_->keys.end() ? std::nullopt : std::optional(it->second);
}

core::rsa::Key GoogleSigningKeys::get(const Outbound& fetch, const std::string& kid, std::int64_t now_ms) {
	if (auto key = fresh(kid, now_ms)) return *key;
	std::uint64_t seen = 0;
	{
		const std::lock_guard lock(state_mutex_);
		seen = generation_;
	}
	const std::lock_guard fetching(fetch_mutex_);
	std::shared_ptr<const Cached> current;
	{
		const std::lock_guard lock(state_mutex_);
		// 待っている間に別の要求が取り直したなら、その結果で答える。
		if (generation_ != seen) current = cached_;
		else if (now_ms < retry_after_) {
			throw AppError(503, "Google signing keys are temporarily unavailable; retry sign-in");
		} else {
			retry_after_ = now_ms + refresh_interval_ms;
		}
	}
	if (!current) {
		try {
			const auto response = fetch_jwks(fetch, "https://www.googleapis.com/oauth2/v3/certs");
			current = std::make_shared<const Cached>(Cached{google_keys(response), now_ms + google_ttl_ms(response)});
		} catch (const std::exception&) {
			throw AppError(503, "Google signing keys could not be verified; retry sign-in");
		}
		const std::lock_guard lock(state_mutex_);
		cached_ = current;
		++generation_;
	}
	const auto it = current->keys.find(kid);
	if (it == current->keys.end()) throw AppError(401, "Google signing key is unavailable");
	return it->second;
}

std::optional<core::rsa::Key> EdgeSigningKeys::get(const Outbound& fetch, const std::string& team_domain, const std::string& kid,
                                                   std::int64_t now_ms, bool allow_stale) {
	std::shared_ptr<Team> team;
	{
		const std::lock_guard lock(mutex_);
		auto& slot = teams_[team_domain];
		if (!slot) slot = std::make_shared<Team>();
		team = slot;
	}
	const auto pick = [&](const std::shared_ptr<const KeySet>& keys) -> std::optional<core::rsa::Key> {
		if (!keys) return std::nullopt;
		const auto it = keys->find(kid);
		return it == keys->end() ? std::nullopt : std::optional(it->second);
	};
	const auto cached = [&](bool stale) -> std::optional<core::rsa::Key> {
		return stale || now_ms - team->fetched_at < edge_ttl_ms ? pick(team->keys) : std::nullopt;
	};
	std::uint64_t seen = 0;
	{
		const std::lock_guard lock(team->state);
		if (auto key = cached(false)) return key;
		seen = team->attempts;
	}
	const std::lock_guard fetching(team->fetch);
	{
		const std::lock_guard lock(team->state);
		if (team->attempts != seen) return cached(allow_stale);
		// 取りに行くのは 1 分に 1 回まで。一度も取れていないうちは 10 秒に 1 回まで。
		const auto interval = team->keys ? refresh_interval_ms : first_retry_interval_ms;
		if (team->attempts > 0 && now_ms - team->last_attempt < interval) return cached(allow_stale);
		team->last_attempt = now_ms;
	}
	std::shared_ptr<const KeySet> keys;
	try {
		keys = std::make_shared<const KeySet>(edge_keys(fetch_jwks(fetch, "https://" + team_domain + "/cdn-cgi/access/certs")));
	} catch (const std::exception&) {
		// 取得できなければ手元の鍵で続ける。
	}
	const std::lock_guard lock(team->state);
	++team->attempts;
	if (!keys) return cached(allow_stale);
	team->keys = keys;
	team->fetched_at = now_ms;
	return pick(keys);
}

} // namespace cr::app

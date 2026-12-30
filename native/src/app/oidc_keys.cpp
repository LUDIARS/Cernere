// Domain: oidc-provider
// @spec OIDC Provider (Cernere を IdP とする OpenID Connect) / 1. 採用フロー / 署名 / 1.1 署名鍵の解決とローテーション
#include "app/oidc_keys.hpp"

#include <algorithm>
#include <stdexcept>

#include "app/oidc_scopes.hpp"
#include "core/log.hpp"
#include "lapilli/crypto.hpp"

namespace cr::app {

namespace {

using Json = lapilli::json::Json;
using core::rsa::Key;

void warn(const std::string& line) { core::log::warn("[oidc] " + line); }

const core::secret_box::Key& require_secret_key(const Config& config) {
	// 平文では保存も読み出しもしない。
	if (!config.secret_key) throw std::runtime_error("CERNERE_SECRET_KEY is not set");
	return *config.secret_key;
}

// JWKS に載せる公開鍵は必ず秘密鍵から作る (public_key_pem の列は改竄を検知できない)。
std::optional<std::pair<std::string, Key>> find_current(io::Database& db, const Config& config) {
	const auto rows = db.query("SELECT kid, private_key_pem FROM oidc_signing_keys WHERE is_current LIMIT 1");
	if (rows.empty()) return std::nullopt;
	const std::string pem = core::secret_box::decrypt(require_secret_key(config), *rows.at(0, "private_key_pem"));
	return std::pair{*rows.at(0, "kid"), Key::private_from_pem(pem)};
}

std::pair<std::string, Key> resolve_stored(io::Database& db, const Config& config, bool require_current) {
	if (auto current = find_current(db, config)) return std::move(*current);
	if (require_current) throw core::ConfigError("missing current OIDC key");
	const auto& secret = require_secret_key(config);
	std::pair<std::string, Key> made{"oidc-" + lapilli::crypto::random_hex(4), Key::generate()};
	try {
		db.query("INSERT INTO oidc_signing_keys (kid, private_key_pem, public_key_pem, is_current) VALUES ($1, $2, $3, true)",
		         {made.first, core::secret_box::encrypt(secret, made.second.private_pem()), made.second.public_pem()});
		return made;
	} catch (const io::DbError&) {
		// 別のプロセスが先に作っていれば、その鍵に揃える (現行の鍵は部分一意 index で 1 本だけ)。
		if (auto concurrent = find_current(db, config)) return std::move(*concurrent);
		throw;
	}
}

} // namespace

OidcKeys OidcKeys::load(io::Database& db, const Config& config, bool require_current) {
	OidcKeys keys;
	if (!config.oidc_keys.enabled) {
		core::log::info("[oidc] disabled (CERNERE_OIDC_MODE=off)");
		return keys;
	}
	const auto published = [&keys](const std::string& kid) {
		return keys.signing_->kid == kid || std::ranges::any_of(keys.previous_, [&](const Entry& e) { return e.kid == kid; });
	};
	const char* source = "env";
	if (config.oidc_keys.signing) {
		keys.signing_ = Entry{config.oidc_keys.kid, *config.oidc_keys.signing};
	} else {
		source = "db";
		try {
			auto [kid, key] = resolve_stored(db, config, require_current);
			keys.signing_ = Entry{std::move(kid), std::move(key)};
		} catch (const std::exception& e) {
			if (require_current) throw core::ConfigError("cannot open the original OIDC signing key");
			warn(std::string("disabled — signing key unavailable: ") + e.what());
			return keys;
		}
		try {
			// 旧い鍵で署名した id_token が残っている間 (TTL) だけ、検証用に公開する。
			const auto rows = db.query("SELECT kid, private_key_pem FROM oidc_signing_keys WHERE retired_at > now() - $1::interval",
			                           {std::to_string(oidc::id_token_ttl) + " seconds"});
			for (std::size_t i = 0; i < rows.size(); ++i) {
				const std::string kid = *rows.at(i, "kid");
				if (published(kid)) continue;
				try {
					const std::string pem = core::secret_box::decrypt(require_secret_key(config), *rows.at(i, "private_key_pem"));
					keys.previous_.push_back({kid, Key::public_from_pem(pem)});
				} catch (const std::exception& e) {
					// 旧い鍵 1 本が壊れていても、現行の鍵の署名と検証は成り立つ。
					warn("skipping retired key kid=" + kid + ": " + e.what());
				}
			}
		} catch (const io::DbError& e) {
			warn(std::string("retired keys unavailable, publishing current key only: ") + e.what());
		}
	}
	for (const auto& [kid, key] : config.oidc_keys.previous) {
		if (published(kid)) {
			warn("ignoring CERNERE_OIDC_PREVIOUS_PUBLIC_KEYS kid=" + kid + " (already published)");
			continue;
		}
		keys.previous_.push_back({kid, key});
	}
	std::string line = "[oidc] enabled (kid=" + keys.signing_->kid + ", source=" + source;
	for (std::size_t i = 0; i < keys.previous_.size(); ++i) line += (i == 0 ? ", previous=" : ",") + keys.previous_[i].kid;
	core::log::info(line + ")");
	return keys;
}

Json OidcKeys::jwks() const {
	Json list = Json::array();
	const auto add = [&list](const Entry& entry) {
		Json jwk = entry.key.public_jwk();
		jwk["kid"] = entry.kid;
		jwk["use"] = "sig";
		jwk["alg"] = "RS256";
		list.push_back(std::move(jwk));
	};
	if (signing_) add(*signing_);
	for (const auto& entry : previous_) add(entry);
	return Json{{"keys", std::move(list)}};
}

Json OidcKeys::status() const {
	Json list = Json::array();
	if (signing_) list.push_back(Json{{"kid", signing_->kid}, {"current", true}});
	for (const auto& entry : previous_) list.push_back(Json{{"kid", entry.kid}, {"current", false}});
	Json out = Json::object();
	out["enabled"] = enabled();
	out["activeKid"] = signing_ ? Json(signing_->kid) : Json(nullptr);
	out["keys"] = std::move(list);
	return out;
}

std::string OidcKeys::sign(const Json& claims, std::int64_t now_secs, std::int64_t ttl_secs) const {
	if (!signing_) throw std::logic_error("OIDC signing keys are not loaded");
	return core::rsa::sign_jwt(claims, signing_->key, signing_->kid, now_secs, ttl_secs);
}

} // namespace cr::app

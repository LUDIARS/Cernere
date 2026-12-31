// Domain: web-frontend
// @spec 画面の配信
#include "app/screens.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>
#include <vector>

#include "app/auth_http.hpp"
#include "app/screen_doors.hpp"
#include "core/log.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/json.hpp"
#include "lapilli/url.hpp"

namespace cr::app::screens {

namespace {

using front::Request;
using front::Response;

constexpr std::string_view assets_prefix = "/assets/";
constexpr std::size_t version_length = 16;
constexpr std::size_t max_target_bytes = 4096;
constexpr std::chrono::seconds policy_lifetime{60};

std::string_view type_of(std::string_view path) {
	constexpr auto types = std::to_array<std::pair<std::string_view, std::string_view>>({
	    {".html", "text/html; charset=utf-8"},
	    {".js", "text/javascript; charset=utf-8"},
	    {".css", "text/css; charset=utf-8"},
	    {".svg", "image/svg+xml"},
	    {".png", "image/png"},
	    {".ico", "image/x-icon"},
	});
	for (const auto& [extension, type] : types) {
		if (path.ends_with(extension)) return type;
	}
	return "text/plain; charset=utf-8";
}

/** パスは、どこで読んでも同じ意味になる書き方だけを受ける。 */
bool plain_path(std::string_view path) {
	if (!path.starts_with('/') || path.starts_with("//")) return false;
	for (std::size_t at = 0; at < path.size(); ++at) {
		const auto c = static_cast<unsigned char>(path[at]);
		if (c <= 0x20 || c >= 0x7f || std::string_view("\\\"<>^`{}").contains(path[at])) return false;
		if (c != '%') continue;
		const auto byte = lapilli::crypto::from_hex(path.substr(at + 1, 2));
		// 区切りと「.」を隠した書き方 (%2F・%5C・%2E) と NUL。
		if (!byte || byte->empty() || std::string_view("/\\.\0", 4).contains(byte->front())) return false;
	}
	for (std::size_t start = 1; start <= path.size();) {
		const auto end = std::min(path.find('/', start), path.size());
		const auto segment = path.substr(start, end - start);
		if (segment == "." || segment == "..") return false;
		start = end + 1;
	}
	return true;
}

bool under(std::string_view path, std::string_view prefix) {
	return path.starts_with(prefix) && (path.size() == prefix.size() || path[prefix.size()] == '/');
}

Response plain(int status, std::string_view body) {
	Response res;
	res.status = status;
	res.headers = {{"Content-Type", "text/plain; charset=utf-8"}, {"Cache-Control", "no-store"}};
	res.body = body;
	return res;
}

/** どの応答にも付ける。Cross-Origin-Opener-Policy は付けない: 別の窓で開いたログインが、開いた側へ結果を返せなくなる。 */
Response secured(Response res) {
	res.headers.emplace_back("Strict-Transport-Security", "max-age=31536000");
	res.headers.emplace_back("X-Content-Type-Options", "nosniff");
	res.headers.emplace_back("Referrer-Policy", "strict-origin-when-cross-origin");
	return res;
}

} // namespace

Route route_of(const Request& request) {
	const std::string_view path = request.path;
	const auto unsafe = [](char c) { return static_cast<unsigned char>(c) <= 0x20 || c == 0x7f || c == '\\'; };
	if (request.target.size() > max_target_bytes || !plain_path(path) || std::ranges::any_of(request.query, unsafe)) return Route::malformed;
	// 本文を持たないはずの要求に本文が付いていたら、読み違えの元なので受けない。
	if (!request.body.empty() && (request.method == "GET" || request.method == "HEAD" || request.method == "DELETE" || request.method == "OPTIONS")) {
		return Route::malformed;
	}
	if (path == "/api/health") return Route::hidden;
	if (under(path, "/screen")) return request.upgrade ? Route::hidden : Route::part;
	for (const std::string_view prefix : {"/api", "/auth", "/ws/project", "/.well-known"}) {
		if (under(path, prefix)) return Route::service;
	}
	// /oidc/consent は画面なので、/oidc の下は名前で分ける。
	for (const std::string_view exact : {"/oidc/authorize", "/oidc/token", "/oidc/userinfo", "/oidc/register", "/oidc/introspect", "/oidc/revoke",
	                                     "/oidc/mcp/refresh/challenge"}) {
		if (path == exact) return Route::service;
	}
	return request.upgrade ? Route::hidden : Route::screen;
}

std::string frame_ancestors(std::span<const std::string> origins) {
	std::string out = "frame-ancestors 'self'";
	std::vector<std::string_view> seen;
	for (const auto& origin : origins) {
		const auto url = lapilli::url::parse(origin);
		if (!url || (url->protocol != "http:" && url->protocol != "https:") || url->origin() != origin) throw std::invalid_argument("invalid embedding origin");
		if (std::ranges::find(seen, origin) != seen.end()) continue;
		seen.emplace_back(origin);
		out += " " + origin;
	}
	return out;
}

namespace {

const std::array<const Page*, 11> pages{&own_data_page, &own_profile_page, &permissions_page, &devices_page, &access_page, &onboarding_page,
                                        &organizations_page, &services_page, &review_page, &consent_page, &oidc_consent_page};
/** 前の版の名前。通知メールやほかのサービスのリンクが指している。 */
constexpr auto old_names = std::to_array<std::pair<std::string_view, std::string_view>>({{"/security", "/devices"}});

const Page* page_at(std::string_view path) {
	const auto found = std::ranges::find(pages, path, &Page::path);
	return found == pages.end() ? nullptr : *found;
}

Html menu(const Visitor& person, const Page& current) {
	const auto row = [&current](std::initializer_list<const Page*> entries) {
		Html out;
		for (const Page* entry : entries) {
			out += html(R"(<a href="{}" {}>{}</a>)", Link(std::string(entry->path)), Flag("aria-current")(entry == &current || (entry == &own_data_page && &current == &own_profile_page)), entry->title);
		}
		return out;
	};
	const Html general = person.approved ? row({&own_data_page, &permissions_page, &organizations_page, &devices_page}) : row({&access_page, &own_profile_page, &devices_page});
	return html(R"(<header class="bar"><a class="brand" href="/">Cernere</a><nav aria-label="メニュー">{}</nav>{}<span class="who">{}</span><button type="button" data-sign-out>ログアウト</button></header>)", general,
	            person.admin && person.approved ? html(R"(<nav class="admin" aria-label="管理者"><span>管理者</span>{}</nav>)", row({&services_page, &review_page})) : Html(), person.name);
}

Response json_part(int status, const Json& body) {
	Response res;
	res.status = status;
	res.headers = {{"Content-Type", "application/json; charset=utf-8"}, {"Cache-Control", "no-store"}};
	res.body = body.dump();
	return res;
}

/** 画面の外枠。title は、ブラウザの題名にもなる。 */
Html framed(const Desk& desk, const Page& page, const Html& body, const std::string& failure) {
	const bool shell = page.audience != Page::For::anyone && &page != &oidc_consent_page && desk.visitor() != nullptr;
	const Html bar = shell ? menu(*desk.visitor(), page) : Html();
	const Html notice = !failure.empty() ? html(R"(<p class="notice bad" role="alert">{}</p>)", failure) : !desk.said.empty() ? html(R"(<p class="notice good" role="status">{}</p>)", desk.said) : Html();
	return html(R"(<div id="screen" data-title="{}">{}<main class="{}"><h1>{}</h1>{}{}{}</main></div>)", page.title, bar, shell ? "page" : "page narrow", page.title, notice, desk.made, body);
}

Html ask_name() {
	return html(R"(<section class="panel"><h2>名前を教えてください</h2><form data-form><label for="displayName">表示名</label>
<input id="displayName" name="displayName" maxlength="80" required autocomplete="nickname"><p class="note">Cernere とつながるサービスに表示される名前です。</p><button class="primary" name="do" value="name">保存</button></form></section>)");
}

constexpr std::string_view internal_failure = "処理できませんでした。少し待ってから、もう一度お試しください。";

Response show(Desk& desk, const Page& asked) {
	int status = 200;
	std::string failure;
	const Page* page = &asked;
	const auto guard = [&](const std::exception& error) {
		const auto known = classify_error(error, false);
		if (is_storage_failure(error) || known.status >= 500) core::log::error("[screens] " + std::string(asked.path) + ": " + error.what());
		status = known.status;
		failure = is_storage_failure(error) || known.status >= 500 ? std::string(internal_failure) : known.message;
	};
	if (page->audience != Page::For::anyone) {
		const Visitor& person = desk.member();
		// 許可待ちの人には、使える画面だけを出す。
		if (!person.approved && !page->while_waiting) page = &access_page;
		else if (page->audience == Page::For::admin && !person.admin) throw AppError(403, "管理者だけが使えます。");
	}
	// 名前の無いアカウントは、先に名前を決める。
	const bool nameless = page->audience != Page::For::anyone && page != &oidc_consent_page && desk.visitor()->name.empty();
	if (const auto operation = desk.field("do"); desk.sent("do")) {
		try {
			(nameless ? own_data_page : *page).act(desk, operation);
		} catch (const std::exception& error) {
			guard(error);
		}
		if (desk.result) return json_part(200, *desk.result);
		if (nameless && failure.empty()) return json_part(200, Json{{"reload", true}});
	}
	Html body;
	try {
		body = nameless ? ask_name() : page->show(desk);
	} catch (const std::exception& error) {
		// 操作の失敗を先に見せる。
		if (failure.empty()) guard(error);
	}
	Response res;
	res.status = status;
	res.headers = {{"Content-Type", "text/html; charset=utf-8"}, {"Cache-Control", "no-store"}};
	res.body = framed(desk, *page, body, failure).str();
	return res;
}

} // namespace

Response Site::part(Desk::Services services, const Request& request, AuthRequestCtx context) {
	if (request.method != "POST") {
		Response res = plain(405, "Method not allowed");
		res.headers.emplace_back("Allow", "POST");
		return secured(std::move(res));
	}
	const std::string_view path = std::string_view(request.path).substr(std::string_view("/screen").size());
	const Page* page = page_at(path);
	if (page == nullptr) return secured(plain(404, "Not found"));
	try {
		Desk desk(services, request, std::move(context));
		try {
			return secured(show(desk, *page));
		} catch (const AppError& refused) {
			Response res;
			res.status = refused.status();
			res.headers = {{"Content-Type", "text/html; charset=utf-8"}, {"Cache-Control", "no-store"}};
			res.body = framed(desk, *page, Html(), refused.what()).str();
			return secured(std::move(res));
		}
	} catch (const ProofNeeded& needed) {
		return secured(json_part(428, Json{{"action", needed.action}, {"resource", needed.resource}}));
	} catch (const LoginNeeded&) {
		return secured(json_part(401, Json{{"error", "Sign in to Cernere"}}));
	} catch (const std::exception& error) {
		core::log::error("[screens] " + request.path + ": " + error.what());
		return secured(json_part(500, Json{{"error", internal_failure}}));
	}
}

Site::Site(std::span<const File> files, OriginSource origins) : origins_(std::move(origins)) {
	std::vector<File> sorted(files.begin(), files.end());
	std::ranges::sort(sorted, {}, &File::path);
	std::string digests;
	for (const auto& file : sorted) {
		assets_.emplace(file.path, Asset{file.content, type_of(file.path)});
		digests += std::string(file.path) + "\n" + lapilli::crypto::sha256_hex(file.content) + "\n";
	}
	version_ = lapilli::crypto::sha256_hex(digests).substr(0, version_length);
}

const Site::Asset* Site::asset(std::string_view path) const {
	if (path.starts_with(assets_prefix)) {
		path.remove_prefix(assets_prefix.size());
		if (path.find('/') != version_length) return nullptr;
		path.remove_prefix(version_length + 1);
		if (!path.starts_with("js/") && !path.starts_with("css/")) return nullptr;
		const auto found = assets_.find(path);
		return found == assets_.end() ? nullptr : &found->second;
	}
	const auto found = assets_.find("static" + std::string(path));
	return found == assets_.end() ? nullptr : &found->second;
}

bool Site::may_wait(const Request& request) const { return door_at(request.path) != nullptr || page_at(request.path) != nullptr; }

Response Site::document(const Request& request) {
	const Door* door = door_at(request.path);
	const Page* page = door == nullptr ? page_at(request.path) : nullptr;
	// ほかのサービスの画面の中に出るのは、ログインと確認の画面だけ。
	const bool embeddable = door != nullptr || page == &consent_page || page == &oidc_consent_page;
	Response res;
	try {
		const std::string policy = embeddable ? embedding_policy() : std::string("frame-ancestors 'self'");
		res.headers = {{"Content-Security-Policy", policy + "; default-src 'self'; img-src 'self' data: blob:; object-src 'none'; base-uri 'self'; form-action 'self'"},
		               {"Content-Type", "text/html; charset=utf-8"},
		               {"Cache-Control", "no-store"}};
	} catch (const std::exception& error) {
		core::log::error(std::string("[screens] embedding policy unavailable: ") + error.what());
		res = plain(503, "Login embedding policy is temporarily unavailable");
		res.headers.emplace_back("Content-Security-Policy", "frame-ancestors 'none'");
		return res;
	}
	const auto title = door != nullptr ? door->title : page->title;
	const auto script = door != nullptr ? door->script : std::string_view("screen");
	const Html body = door != nullptr ? door->body(request) : html(R"(<div id="screen"><main class="page"><p class="note" role="status">読み込んでいます…</p></main></div>)");
	res.body = html(R"(<!doctype html>
<html lang="ja"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1"><title>{} - Cernere</title>
<link rel="icon" type="image/svg+xml" href="/favicon.svg"><link rel="apple-touch-icon" href="/apple-touch-icon.png">
<link rel="stylesheet" href="/assets/{}/css/app.css"><script type="module" src="/assets/{}/js/{}.js"></script></head>
<body>{}<noscript><p class="notice bad">パスキーを使うため、JavaScript を有効にしてください。</p></noscript></body></html>)", title, version_, version_, script, body).str();
	return res;
}

Response Site::answer(const Request& request) {
	if (request.method != "GET" && request.method != "HEAD") {
		Response res = plain(405, "Method not allowed");
		res.headers.emplace_back("Allow", "GET, HEAD");
		return secured(std::move(res));
	}
	if (may_wait(request)) return secured(document(request));
	if (const auto moved = std::ranges::find(old_names, std::string_view(request.path), [](const auto& entry) { return entry.first; }); moved != old_names.end()) {
		Response res = plain(302, "Moved");
		res.headers.emplace_back("Location", std::string(moved->second));
		return secured(std::move(res));
	}
	const Asset* found = asset(request.path);
	if (found == nullptr) return secured(plain(404, "Not found"));
	// 版の付いたアドレスの中身は変わらない。前の版の画面から来た要求には今の物を返すが、覚えさせない。
	const std::string_view cache = !request.path.starts_with(assets_prefix)                                     ? "public, max-age=3600"
	                               : request.path.compare(assets_prefix.size(), version_length, version_) == 0 ? "public, max-age=31536000, immutable"
	                                                                                                            : "no-cache";
	Response res;
	res.headers = {{"Content-Type", std::string(found->type)}, {"Cache-Control", std::string(cache)}};
	res.body = found->content;
	return secured(std::move(res));
}

std::string Site::embedding_policy() {
	const auto now = std::chrono::steady_clock::now();
	{
		const std::lock_guard lock(policy_mu_);
		if (now < policy_until_) return policy_;
	}
	auto policy = frame_ancestors(origins_());
	const std::lock_guard lock(policy_mu_);
	policy_ = policy;
	policy_until_ = now + policy_lifetime;
	return policy;
}

} // namespace cr::app::screens

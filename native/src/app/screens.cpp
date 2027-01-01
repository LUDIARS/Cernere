// Domain: web-frontend
// @spec 画面の配信
#include "app/screens.hpp"

#include <algorithm>
#include <array>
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

constexpr std::string_view assets_prefix = "/assets/", part_prefix = "/screen/";
constexpr std::size_t version_length = 16;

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

Response plain(int status, std::string_view body) {
	Response res;
	res.status = status;
	res.headers = {{"Content-Type", "text/plain; charset=utf-8"}, {"Cache-Control", "no-store"}};
	res.body = body;
	return res;
}

const std::array pages{&own_data_page, &own_profile_page, &permissions_page, &devices_page, &logins_page, &access_page, &onboarding_page,
                       &organizations_page, &services_page, &review_page, &consent_page, &oidc_consent_page, &concordia_page, &connect_page};
/** 前の版の名前。通知メール、ほかのサービスのリンク、人のブックマークが指している。 */
constexpr auto old_names = std::to_array<std::pair<std::string_view, std::string_view>>({
    {"/security", "/devices"}, {"/passkeys/register", "/devices"}, {"/account-recovery", "/admin/access"}, {"/continue", "/login"},
    {"/login/google/callback", "/login"}});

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
	const Html general = person.approved ? row({&own_data_page, &permissions_page, &organizations_page, &devices_page, &logins_page}) : row({&access_page, &own_profile_page, &devices_page, &logins_page});
	const Html admin = person.admin && person.approved ? html(R"(<nav class="admin" aria-label="管理者"><span>管理者</span>{}</nav>)", row({&services_page, &review_page})) : Html();
	return html(R"(<header class="bar"><a class="brand" href="/">Cernere</a><nav aria-label="メニュー">{}</nav><div class="who"><span>{}</span><button type="button" data-sign-out>ログアウト</button></div>{}</header>)", general,
	            person.name, admin);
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
	const bool shell = !page.alone && desk.visitor() != nullptr;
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
	const bool nameless = !page->alone && desk.visitor()->name.empty();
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

bool is_part(std::string_view path) { return path.starts_with(part_prefix); }

Response Site::part(Desk::Services services, const Request& request, AuthRequestCtx context) {
	const Page* page = page_at(std::string_view(request.path).substr(part_prefix.size() - 1));
	if (page == nullptr) return plain(404, "Not found");
	try {
		Desk desk(services, request, std::move(context));
		try {
			return show(desk, *page);
		} catch (const AppError& refused) {
			Response res;
			res.status = refused.status();
			res.headers = {{"Content-Type", "text/html; charset=utf-8"}, {"Cache-Control", "no-store"}};
			res.body = framed(desk, *page, Html(), refused.what()).str();
			return res;
		}
	} catch (const ProofNeeded& needed) {
		return json_part(428, Json{{"action", needed.action}, {"resource", needed.resource}});
	} catch (const LoginNeeded&) {
		return json_part(401, Json{{"error", "Sign in to Cernere"}});
	} catch (const std::exception& error) {
		core::log::error("[screens] " + request.path + ": " + error.what());
		return json_part(500, Json{{"error", internal_failure}});
	}
}

Site::Site(std::span<const File> files) {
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

namespace {

constexpr std::string_view no_framing = "frame-ancestors 'none'; object-src 'none'; base-uri 'self'";

/** 外側の HTML。script は js/ の名前で、空なら動きの無い画面。 */
Response document(int status, const std::string& framing, std::string_view version, std::string_view title, std::string_view script, const Html& body) {
	const Html code = script.empty() ? Html() : html(R"(<script type="module" src="/assets/{}/js/{}.js"></script>)", version, script);
	Response res;
	res.status = status;
	res.headers = {{"Content-Security-Policy", framing + "; default-src 'self'; img-src 'self' data: blob:; form-action 'self'"},
	               {"Content-Type", "text/html; charset=utf-8"},
	               {"Cache-Control", "no-store"}};
	res.body = html(R"(<!doctype html>
<html lang="ja"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1"><title>{} - Cernere</title>
<link rel="icon" type="image/svg+xml" href="/favicon.svg"><link rel="apple-touch-icon" href="/apple-touch-icon.png">
<link rel="stylesheet" href="/assets/{}/css/app.css">{}</head>
<body>{}<noscript><p class="notice bad">パスキーを使うため、JavaScript を有効にしてください。</p></noscript></body></html>)", title, version, code, body).str();
	return res;
}

} // namespace

Response Site::answer(const Request& request, const Policy& policy) const {
	const std::string_view path = request.path;
	if (const Door* door = door_at(path)) return document(200, policy(), version_, door->title, door->script, door->body(request));
	if (const Page* page = page_at(path)) {
		return document(200, page->embeddable ? policy() : std::string(no_framing), version_, page->title, "screen",
		                html(R"(<div id="screen"><main class="page"><p class="note" role="status">読み込んでいます…</p></main></div>)"));
	}
	if (const auto moved = std::ranges::find(old_names, path, [](const auto& entry) { return entry.first; }); moved != old_names.end()) {
		Response res = plain(302, "Moved");
		res.headers.emplace_back("Location", std::string(moved->second));
		return res;
	}
	const Asset* found = asset(path);
	if (found == nullptr) {
		if (path.starts_with(assets_prefix) || path.substr(path.rfind('/')).contains('.')) return plain(404, "Not found");
		return document(404, std::string(no_framing), version_, "画面がありません", "",
		                html(R"(<main class="page narrow"><h1>この画面はありません</h1><section class="panel"><p>アドレスが違うか、今の Cernere では使わなくなった画面です。</p><a class="button primary" href="/">Cernere を開く</a></section></main>)"));
	}
	// 版の付いたアドレスの中身は変わらない。前の版の画面から来た要求には今の物を返すが、覚えさせない。
	const std::string_view cache = !path.starts_with(assets_prefix)                                     ? "public, max-age=3600"
	                               : path.substr(assets_prefix.size()).starts_with(version_) ? "public, max-age=31536000, immutable"
	                                                                                         : "no-cache";
	Response res;
	res.headers = {{"Content-Type", std::string(found->type)}, {"Cache-Control", std::string(cache)}};
	res.body = found->content;
	return res;
}

} // namespace cr::app::screens

// Domain: web-frontend
// @spec 画面の配信 / 4. 画面の一覧
// 管理者の画面: サービスのトークン発行と、利用者の審査。
#include <algorithm>
#include <array>

#include "app/screen_desk.hpp"
#include "app/session_registry.hpp"
#include "lapilli/text.hpp"

namespace cr::app::screens {

namespace {

// ── サービスのトークン ──

Json definition_from(const std::string& source) {
	const auto parsed = lapilli::json::try_parse(source);
	if (!parsed || !parsed->is_object()) throw AppError(400, "サービスの定義が JSON として読めません。");
	return *parsed;
}

/** ログインの戻り先と aud だけを差し替えた定義。hub_url は、空なら今の値のまま。 */
Json with_login_settings(Json definition, const std::string& lines, std::string hub) {
	Json origins = Json::array();
	const auto tidy = [](std::string value) {
		value = lapilli::text::js_trim(value);
		while (value.ends_with('/')) value.pop_back();
		return value;
	};
	for (std::size_t start = 0; start <= lines.size();) {
		const auto end = std::min(lines.find('\n', start), lines.size());
		if (auto origin = tidy(lines.substr(start, end - start)); !origin.empty() && std::ranges::find(origins, Json(origin)) == origins.end()) origins.push_back(std::move(origin));
		start = end + 1;
	}
	definition["composite_origins"] = std::move(origins);
	if (hub = tidy(std::move(hub)); !hub.empty()) definition["hub_url"] = hub;
	return definition;
}

/** 一度だけ見せる鍵。画面を離れると、もう出せない。 */
Html credentials(const Json& made) {
	Html rows;
	for (const auto& [label, key] : std::to_array<std::pair<std::string_view, const char*>>({{"Client ID", "clientId"}, {"Client Secret", "clientSecret"}})) {
		rows += html(R"(<div class="card row"><div><strong>{}</strong><p><code>{}</code></p></div><button type="button" data-copy="{}">コピー</button></div>)", label, text(made, key), text(made, key));
	}
	return html(R"(<section class="panel secret" role="status"><h2>発行したトークン</h2><p class="red">Client Secret は、この画面に 1 回だけ出ます。閉じる前に、使うサービスの設定に入れてください。</p>{}</section>)", rows);
}

void act_on_services(Desk& desk, const std::string& operation) {
	const auto key = desk.at("key");
	if (operation == "register") {
		desk.made = credentials(desk.ask("managed_project", "register", definition_from(desk.field("definition"))));
		desk.say("サービスを登録しました。");
	} else if (operation == "rotate") {
		desk.made = credentials(desk.ask("managed_project", "rotate_secret", Json{{"key", key}}));
		desk.say("トークンを作り直しました。前のトークンは、もう使えません。");
	} else if (operation == "stop") {
		desk.ask("managed_project", "delete", Json{{"key", key}});
		desk.say("サービスを止めました。");
	} else if (operation == "login" || operation == "definition") {
		Json definition = operation == "definition"
		    ? definition_from(desk.field("definition"))
		    : with_login_settings(desk.ask("managed_project", "get", Json{{"key", key}}).at("schemaDefinition"), desk.field("origins"), desk.field("hub_url"));
		definition["key"] = key;
		if (definition.contains("project") && definition.at("project").is_object()) definition["project"]["key"] = key;
		desk.ask("managed_project", "update_schema", definition);
		desk.say("保存しました。");
	} else if (operation != "template") {
		unknown_operation();
	}
}

Html status_badges(const Json& service) {
	if (!truth(service, "isActive")) return html(R"(<span class="badge red">停止</span>)");
	const auto count = service.value("connectionCount", 0);
	return count > 0 ? html(R"(<span class="badge green">接続中 {}</span>)", count) : html(R"(<span class="badge">未接続</span>)");
}

Html list_services(Desk& desk) {
	Html rows, choices = html(R"(<option value="_template">空のひな形</option>)");
	for (const auto& service : desk.ask("managed_project", "list")) {
		rows += html(R"(<a class="card row" href="/admin/services?key={}"><div><strong>{}</strong><p class="note"><code>{}</code> {}</p></div>{}</a>)", text(service, "key"), text(service, "name"),
		             text(service, "key"), text(service, "description"), status_badges(service));
	}
	if (rows.empty()) rows = html(R"(<p class="note">登録したサービスはまだありません。</p>)");
	const auto chosen = desk.field("template");
	for (const auto& entry : desk.ask("managed_project", "templates")) {
		choices += html(R"(<option value="{}" {}>{}</option>)", text(entry, "key"), portus::markup::selected(text(entry, "key") == chosen), text(entry, "name"));
	}
	std::string definition = desk.field("definition");
	if (desk.field("do") == "template") definition = desk.ask("managed_project", "get_template", Json{{"key", chosen}}).dump(2);
	if (!desk.made.empty()) definition.clear();
	return html(R"(<section class="panel"><h2>登録したサービス</h2>{}</section>
<section class="panel"><h2>サービスを登録して、トークンを発行する</h2>
<form data-form class="row"><select name="template" aria-label="ひな形">{}</select><button name="do" value="template">ひな形を読み込む</button></form>
<form data-form><label for="definition">サービスの定義 (JSON)</label><textarea id="definition" name="definition" rows="14" class="code" spellcheck="false" required>
{}</textarea><button class="primary" name="do" value="register">登録して発行する</button></form></section>)",
	            rows, choices, definition);
}

Html service_detail(Desk& desk, const std::string& key) {
	const Json service = desk.ask("managed_project", "get", Json{{"key", key}});
	const Json definition = service.value("schemaDefinition", Json::object());
	const Json live = desk.ask("managed_project", "connections", Json{{"projectKey", key}});
	std::string origins;
	for (const auto& origin : definition.value("composite_origins", Json::array())) origins += (origins.empty() ? "" : "\n") + origin.get<std::string>();
	const bool active = truth(service, "isActive");
	const auto name = text(service, "name");
	const Html token = active ? html(R"(<form data-form><button class="danger" name="do" value="rotate" data-confirm="{} のトークンを作り直しますか？ 前のトークンはすぐ使えなくなり、新しいトークンを入れるまでサービスはつながりません。">トークンを作り直す</button></form>)", name)
	                          : html(R"(<p class="red">このサービスは止まっています。</p>)");
	const auto asked = desk.field("do"), edited = desk.field("definition");
	Html settings;
	if (active) {
		settings = html(R"(<section class="panel"><h2>ログインの戻り先</h2><form data-form>
<label for="origins">Cernere でログインしたあと、戻ってよいオリジン (1 行に 1 つ、https)</label><textarea id="origins" name="origins" rows="3" class="code" spellcheck="false">
{}</textarea><label for="hub_url">hub_url (サービス向けトークンの aud)</label><input id="hub_url" name="hub_url" class="code" value="{}" placeholder="https://example.com">
<button class="primary" name="do" value="login">保存</button></form></section>
<section class="panel"><details><summary>サービスの定義 (JSON)</summary><form data-form><textarea name="definition" rows="18" class="code" spellcheck="false" aria-label="サービスの定義" required>
{}</textarea><button class="primary" name="do" value="definition">保存</button></form></details></section>
<section class="panel"><h2>サービスを止める</h2><p class="note">トークンが使えなくなり、このサービスへのログインもできなくなります。</p>
<form data-form><button class="danger" name="do" value="stop" data-confirm="{} を止めますか？">止める</button></form></section>)",
		                asked == "login" ? desk.field("origins") : origins, asked == "login" ? desk.field("hub_url") : text(definition, "hub_url"),
		                asked == "definition" ? edited : definition.dump(2), name);
	}
	return html(R"(<p><a href="/admin/services">サービスの一覧へ</a></p><section class="panel"><h2>{}</h2><p class="note">{}</p>
<dl><dt>キー</dt><dd><code>{}</code></dd><dt>Client ID</dt><dd><code>{}</code></dd><dt>接続</dt><dd>{} 本</dd><dt>最後の接続</dt><dd>{}</dd><dt>登録</dt><dd>{}</dd></dl>{}</section>{})",
	            name, text(service, "description"), key, text(service, "clientId"), live.value("connectionCount", 0),
	            text(live, "lastConnectedAt").empty() ? html("なし") : when(text(live, "lastConnectedAt")), when(text(service, "createdAt")), token, settings);
}

Html show_services(Desk& desk) {
	const auto key = desk.at("key");
	return key.empty() ? list_services(desk) : service_detail(desk, key);
}

// ── 利用者の審査 ──

struct DecisionView {
	std::string_view status, decision, label, reason;
};
constexpr std::array<DecisionView, 4> decisions{{{"pending", "approve", "許可する", "verified_out_of_band"},
                                                 {"pending", "reject", "拒否する", "not_verified"},
                                                 {"active", "lock", "停止する", "admin_lock"},
                                                 {"locked", "unlock", "停止を解除する", "admin_unlock"}}};
constexpr std::array<std::pair<std::string_view, std::string_view>, 4> tabs{{{"requests", "審査待ち"}, {"pending", "許可待ち (未申請を含む)"}, {"active", "許可済み"}, {"locked", "停止中"}}};

/** 一度だけ見せる回復リンク。token はアドレスの # の後ろに置くので、サーバの記録には残らない。 */
Html recovery_link(Desk& desk, const Json& grant) {
	const auto link = desk.services.auth.config.frontend_url + "/recover#token=" + text(grant, "token");
	return html(R"(<section class="panel secret" role="status"><h2>回復リンク</h2><p>本人確認をした窓口から、本人へ渡してください。{} まで使えます。閉じると、もう出せません。</p>
<div class="card row"><code>{}</code><button type="button" data-copy="{}">コピー</button></div>
<form data-form><input type="hidden" name="grantId" value="{}"><button class="danger" name="do" value="revoke_recovery">このリンクを取り消す</button></form></section>)",
	            when(text(grant, "expiresAt")), link, link, text(grant, "grantId"));
}

void act_on_review(Desk& desk, const std::string& operation) {
	if (operation == "issue_recovery") {
		desk.made = recovery_link(desk, desk.ask("account_recovery", "issue", Json{{"userId", desk.field("userId")}, {"revokeAllExistingPasskeys", true}}));
		return;
	}
	if (operation == "revoke_recovery") {
		desk.ask("account_recovery", "revoke", Json{{"grantId", desk.field("grantId")}});
		desk.say("回復リンクを取り消しました。");
		return;
	}
	const auto found = std::ranges::find(decisions, operation, &DecisionView::decision);
	if (found == decisions.end()) unknown_operation();
	const auto revision = lapilli::json::try_parse(desk.field("revision"));
	const auto user = desk.field("userId");
	desk.ask("user_access", "decide", Json{{"userId", user}, {"decision", operation}, {"expectedRevision", revision.value_or(Json())}, {"reasonCode", std::string(found->reason)}});
	// 許可の状態が変わった人の接続は、古い権限のまま残さない。
	desk.services.registry.close_user(lapilli::text::ascii_lower(user), "Account access changed");
	desk.say("保存しました。");
}

std::string origin_label(const Json& item) {
	const auto origin = text(item, "registrationOrigin");
	if (truth(item, "exception") || origin == "outside_venue") return "会場の外からの登録";
	if (origin == "venue") return "会場で登録 (自動許可)";
	if (origin == "discord_vob") return "V.O.B (Discord) から登録";
	return {};
}

Html show_review(Desk& desk) {
	const auto asked = desk.at("status");
	const std::string status = std::ranges::contains(tabs, std::string_view(asked), [](const auto& tab) { return tab.first; }) ? asked : "requests";
	Html links, rows;
	for (const auto& [value, label] : tabs) links += html(R"(<a class="tab" href="/admin/access?status={}" {}>{}</a>)", value, Flag("aria-current")(value == status), label);
	const Json found = desk.ask("user_access", "list", Json{{"status", status}});
	for (const auto& item : found.at("items")) {
		const auto user = text(item, "userId"), name = text(item, "displayName"), origin = origin_label(item);
		const Json request = item.value("request", Json());
		Html buttons;
		for (const auto& decision : decisions) {
			if (decision.status == text(item, "status") && user != desk.member().id) buttons += html(R"(<button name="do" value="{}">{}</button>)", decision.decision, decision.label);
		}
		if (text(item, "status") == "active" && user != desk.member().id) {
			buttons += html(R"(<button name="do" value="issue_recovery" data-confirm="{} の回復リンクを出しますか？ 別の窓口で本人だと確かめてから渡してください。回復が終わると、今までのパスキーとログインはすべて使えなくなります。">回復リンクを出す</button>)",
			                name.empty() ? user : name);
		}
		rows += html(R"(<form class="card" data-form><h3>{}</h3><p class="note"><code>{}</code></p><p class="note">登録 {}{}</p>{}
<input type="hidden" name="userId" value="{}"><input type="hidden" name="revision" value="{}"><div class="actions">{}</div></form>)",
		             name.empty() ? std::string("(名前未設定)") : name, user, when(text(item, "createdAt")), origin.empty() ? std::string() : " / " + origin,
		             request.is_object() ? html(R"(<p class="quote">{}</p><p class="note">申請 {}</p>)", text(request, "purpose"), when(text(request, "createdAt"))) : Html(), user,
		             item.value("revision", Json(0)).dump(), buttons);
	}
	if (rows.empty()) rows = html(R"(<p class="note">該当する人はいません。</p>)");
	return html(R"(<nav class="tabs">{}</nav><section class="panel"><p class="note">表示名や申請の文だけで本人と決めず、別の連絡手段で確かめてから許可してください。決定のたびに、この端末のパスキーで確認します。</p>{}</section>)", links, rows);
}

// ── Concordia の初回設定 ──

/** 本人用の管理画面から別の窓で開き、2 回のパスキーで認可を渡す。動きは js/concordia.js。渡す相手は設定だけが決める。 */
Html show_concordia(Desk& desk) {
	const auto& bind = desk.services.auth.config.concordia_bind;
	if (!bind || desk.services.owner_receiver.empty()) throw AppError(404, "この環境では使いません。");
	return html(R"(<section class="panel" data-concordia data-site="{}" data-receiver="{}"><p>拠点 <strong>{}</strong>、設定値 <strong>org</strong></p>
<p class="note">受け渡し先 <bdi>{}</bdi></p><p role="status" data-status>本人用の管理画面と接続しています。</p>
<div class="actions"><button type="button" data-close>閉じる</button><button class="primary" type="button" data-approve hidden></button></div></section>)",
	            bind->site, desk.services.owner_receiver, bind->site, desk.services.owner_receiver);
}
void act_on_concordia(Desk&, const std::string&) { unknown_operation(); }

} // namespace

const Page services_page{"/admin/services", "サービスのトークン", Page::For::admin, false, false, false, show_services, act_on_services};
const Page review_page{"/admin/access", "利用者の審査", Page::For::admin, false, false, false, show_review, act_on_review};
const Page concordia_page{"/settings/concordia-approval", "Concordia の初回設定", Page::For::admin, false, true, false, show_concordia, act_on_concordia};

} // namespace cr::app::screens

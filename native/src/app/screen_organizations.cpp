// Domain: web-frontend
// @spec 画面の配信 / 4. 画面の一覧
// 組織: 一覧、メンバー、役割。可否は member / organization の操作が決める。ここは選べるものを絞って見せるだけ。
#include <algorithm>
#include <array>
#include <set>

#include "app/screen_desk.hpp"

namespace cr::app::screens {

namespace {

struct RoleView {
	std::string_view value, label;
	int rank;
};
constexpr std::array<RoleView, 5> roles{{{"owner", "オーナー", 4}, {"admin", "管理者", 3}, {"maintainer", "メンテナ", 3}, {"leader", "リーダー", 2}, {"member", "メンバー", 1}}};
constexpr int system_admin_rank = 5, manager_rank = 2;

int rank_of(std::string_view role) {
	const auto found = std::ranges::find(roles, role, &RoleView::value);
	return found == roles.end() ? 0 : found->rank;
}

Html role_options(std::string_view current, int limit) {
	Html out;
	for (const auto& role : roles) {
		if (role.rank <= limit || role.value == current) out += html(R"(<option value="{}" {}>{}</option>)", role.value, portus::markup::selected(role.value == current), role.label);
	}
	return out;
}

std::string label_of(const Json& user) {
	const auto name = text(user, "displayName"), login = text(user, "login");
	return name.empty() ? login : name;
}

void act(Desk& desk, const std::string& operation) {
	const auto id = desk.at("id"), user = desk.field("userId");
	if (operation == "create") {
		const Json made = desk.ask("organization", "create", Json{{"name", desk.field("name")}, {"slug", desk.field("slug")}, {"description", desk.field("description")}});
		desk.result = Json{{"go", "/organizations?id=" + text(made, "id")}};
	} else if (operation == "update") {
		desk.ask("organization", "update", Json{{"organizationId", id}, {"name", desk.field("name")}, {"description", desk.field("description")}});
		desk.say("保存しました。");
	} else if (operation == "delete") {
		desk.ask("organization", "delete", Json{{"organizationId", id}});
		desk.result = Json{{"go", "/organizations"}};
	} else if (operation == "add") {
		desk.ask("member", "add", Json{{"organizationId", id}, {"userId", user}, {"role", desk.field("role")}});
		desk.say("メンバーを追加しました。");
	} else if (operation == "role") {
		desk.ask("member", "update_role", Json{{"organizationId", id}, {"userId", user}, {"role", desk.field("role")}});
		desk.say("役割を変えました。");
	} else if (operation == "remove") {
		desk.ask("member", "remove", Json{{"organizationId", id}, {"userId", user}});
		desk.say("メンバーを外しました。");
	} else if (operation != "search" && !act_on_glab(desk, operation)) {
		unknown_operation();
	}
}

Html list(Desk& desk) {
	const auto& me = desk.member();
	Html rows, memberships;
	for (const auto& organization : desk.ask("organization", "list")) {
		const auto role = text(organization, "myRole");
		const auto found = std::ranges::find(roles, role, &RoleView::value);
		const auto label = found == roles.end() ? std::string_view(role) : found->label;
		const auto id = text(organization, "id"), name = text(organization, "name");
		rows += html(R"(<a class="card row" href="/organizations?id={}"><div><strong>{}</strong><p class="note">{}</p></div><span class="badge blue">{}</span></a>)",
		             id, name, text(organization, "slug"), label);
		memberships += html(R"(<p><strong>{}</strong>（{}）<br>組織UUID<br><code>{}</code></p>)", name, label, id);
	}
	if (rows.empty()) rows = html(R"(<p class="note">所属している組織はまだありません。</p>)");
	Html create;
	if (me.admin) {
		create = html(R"(<section class="panel"><h2>組織を作る</h2><form data-form><label for="name">名前</label><input id="name" name="name" required value="{}">
<label for="slug">短い名前 (英数字)</label><input id="slug" name="slug" required value="{}"><label for="description">説明</label><input id="description" name="description" value="{}">
<button class="primary" name="do" value="create">作る</button></form></section>)", desk.field("name"), desk.field("slug"), desk.field("description"));
	}
	return html(R"(<details class="panel"><summary>本人UUIDと所属を確認</summary>
<p>本人UUID<br><code>{}</code></p><p>Cernere での権限　{}</p>{}</details>
<section class="panel"><h2>所属している組織</h2>{}</section>{})",
	            me.id, me.admin ? "管理者" : "一般", memberships, rows, create);
}

Html candidates(Desk& desk, const std::set<std::string>& members, int rank) {
	const auto query = desk.field("query");
	Html found;
	if (desk.field("do") == "search" && !query.empty()) {
		for (const auto& user : desk.ask("user", "search", Json{{"query", query}})) {
			if (members.contains(text(user, "id"))) continue;
			found += html(R"(<form class="card row" data-form><div><strong>{}</strong><p class="note">{}</p></div><input type="hidden" name="userId" value="{}">
<select name="role" aria-label="役割">{}</select><button class="primary" name="do" value="add">追加</button></form>)",
			              label_of(user), text(user, "login"), text(user, "id"), role_options("member", rank));
		}
		if (found.empty()) found = html(R"(<p class="note">追加できる人は見つかりませんでした。</p>)");
	}
	return html(R"(<section class="panel"><h2>メンバーを追加する</h2><form data-form class="row"><input name="query" value="{}" minlength="2" required aria-label="名前かログイン ID" placeholder="名前かログイン ID">
<button name="do" value="search">さがす</button></form>{}</section>)", query, found);
}

Html detail(Desk& desk, const std::string& id) {
	const Json organization = desk.ask("organization", "get", Json{{"organizationId", id}});
	const Json members = desk.ask("member", "list", Json{{"organizationId", id}});
	std::set<std::string> online, present;
	for (const auto& entry : desk.ask("organization", "presence", Json{{"organizationId", id}})) {
		if (truth(entry, "online")) online.insert(text(entry, "userId"));
	}
	const Visitor& me = desk.member();
	// 所属していれば、その役割が先に効く。所属していない管理者は、すべて扱える。
	int rank = me.admin ? system_admin_rank : 0;
	for (const auto& member : members) {
		present.insert(text(member, "userId"));
		if (text(member, "userId") == me.id) rank = rank_of(text(member, "role"));
	}
	Html rows;
	for (const auto& member : members) {
		const auto user = text(member, "userId"), role = text(member, "role");
		const bool editable = rank >= manager_rank && user != me.id && rank_of(role) <= rank;
		const auto found = std::ranges::find(roles, role, &RoleView::value);
		const Html controls = editable ? html(R"(<select name="role" aria-label="役割">{}</select><button name="do" value="role">変更</button>
<button class="danger" name="do" value="remove" data-confirm="{} さんをこの組織から外しますか？">外す</button>)", role_options(role, rank), label_of(member))
		                               : html(R"(<span class="badge blue">{}</span>)", found == roles.end() ? std::string_view(role) : found->label);
		rows += html(R"(<form class="card row" data-form><div><strong>{}{}</strong><p class="note">{}{}</p></div><input type="hidden" name="userId" value="{}">{}</form>)", label_of(member),
		             user == me.id ? " (自分)" : "", text(member, "login"), online.contains(user) ? " / 接続中" : "", user, controls);
	}
	Html manage;
	if (me.admin) {
		manage = html(R"(<section class="panel"><h2>組織の設定</h2><form data-form><label for="name">名前</label><input id="name" name="name" required value="{}">
<label for="description">説明</label><input id="description" name="description" value="{}"><div class="actions">
<button class="danger" name="do" value="delete" formnovalidate data-confirm="「{}」を削除しますか？ メンバーの所属も消え、元に戻せません。">組織を削除</button><button class="primary" name="do" value="update">保存</button></div></form></section>)",
		              text(organization, "name"), text(organization, "description"), text(organization, "name"));
	}
	return html(R"(<p><a href="/organizations">組織の一覧へ</a></p><section class="panel"><h2>{}</h2><p class="note">{}</p>{}</section>{}{}{})", text(organization, "name"),
	            text(organization, "description"), rows, rank >= manager_rank ? candidates(desk, present, rank) : Html(), glab_members(desk, id), manage);
}

Html show(Desk& desk) {
	const auto id = desk.at("id");
	return id.empty() ? list(desk) : detail(desk, id);
}

} // namespace

const Page organizations_page{"/organizations", "組織", Page::For::member, false, false, false, show, act};

} // namespace cr::app::screens

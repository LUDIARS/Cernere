// Domain: web-frontend
// @spec 画面の配信 / 4. 画面の一覧
// 本人の画面: 自分のデータ、サービスの権限、端末とログイン、ログイン履歴、利用の許可、はじめの設定。
#include <algorithm>
#include <array>
#include <map>

#include "app/screen_desk.hpp"
#include "lapilli/text.hpp"

namespace cr::app::screens {

namespace {

constexpr std::array<std::pair<const char*, std::string_view>, 4> profile_fields{{{"roleTitle", "役割"}, {"bio", "自己紹介"}, {"expertise", "得意分野"}, {"hobbies", "趣味"}}};

Json words_of(const std::string& line) {
	Json out = Json::array();
	for (std::size_t start = 0; start <= line.size();) {
		const auto end = std::min(line.find(',', start), line.size());
		if (auto word = lapilli::text::js_trim(line.substr(start, end - start)); !word.empty()) out.push_back(std::move(word));
		start = end + 1;
	}
	return out;
}

std::string line_of(const Json& words) {
	std::string out;
	if (!words.is_array()) return out;
	for (const auto& word : words) {
		if (word.is_string()) out += (out.empty() ? "" : ", ") + word.get<std::string>();
	}
	return out;
}

std::string shown(const Json& value) {
	if (value.is_null() || value == "") return "未入力";
	if (value.is_boolean()) return value.get<bool>() ? "はい" : "いいえ";
	return value.is_string() ? value.get<std::string>() : value.dump();
}

void act_on_own_data(Desk& desk, const std::string& operation) {
	if (operation == "name") {
		desk.ask("profile", "set_display_name", Json{{"displayName", desk.field("displayName")}});
		desk.rename(lapilli::text::js_trim(desk.field("displayName")));
		desk.say("表示名を保存しました。");
	} else if (operation == "profile") {
		desk.ask("profile", "update", Json{{"roleTitle", desk.field("roleTitle")}, {"bio", desk.field("bio")}, {"expertise", words_of(desk.field("expertise"))}, {"hobbies", words_of(desk.field("hobbies"))}});
		Json privacy = Json::object();
		for (const auto& [key, label] : profile_fields) privacy[key] = std::ranges::contains(desk.fields("public"), std::string(key));
		desk.ask("profile", "update_privacy", Json{{"privacy", privacy}});
		desk.say("保存しました。");
	} else {
		unknown_operation();
	}
}

Html name_form(const std::string& name) {
	return html(R"(<form data-form><label for="displayName">表示名</label>
<input id="displayName" name="displayName" value="{}" maxlength="80" required autocomplete="nickname">
<p class="note">Cernere とつながるサービスに表示される名前です。</p><button class="primary" name="do" value="name">保存</button></form>)", name);
}

Html show_own_profile(Desk& desk) {
	const Json profile = desk.ask("profile", "get");
	Html switches;
	for (const auto& [key, label] : profile_fields) {
		switches += html(R"(<label class="check"><input type="checkbox" name="public" value="{}" {}>{}</label>)", key, portus::markup::checked(truth(profile.value("privacy", Json()), key)), label);
	}
	return html(R"(<section class="panel"><h2>名前</h2>{}</section>
<section class="panel"><h2>プロフィール</h2><form data-form>
<label for="roleTitle">役割</label><input id="roleTitle" name="roleTitle" value="{}">
<label for="bio">自己紹介</label><textarea id="bio" name="bio" rows="4">
{}</textarea>
<label for="expertise">得意分野 (カンマ区切り)</label><input id="expertise" name="expertise" value="{}">
<label for="hobbies">趣味 (カンマ区切り)</label><input id="hobbies" name="hobbies" value="{}">
<fieldset><legend>ほかの人に見せる項目</legend>{}</fieldset>
<button class="primary" name="do" value="profile">保存</button></form></section>)",
	            name_form(desk.member().name), text(profile, "roleTitle"), text(profile, "bio"), line_of(profile.value("expertise", Json())),
	            line_of(profile.value("hobbies", Json())), switches);
}

Html show_own_data(Desk& desk) {
	Html services;
	for (const auto& project : desk.ask("managed_project", "my_data_all")) {
		const Json data = project.value("data", Json());
		if (!data.is_object() || std::ranges::none_of(data, [](const Json& value) { return !value.is_null() && value != ""; })) continue;
		Html rows;
		for (const auto& [column, definition] : project.at("schema").items()) {
			const auto label = text(definition, "description");
			rows += html(R"(<dt>{}</dt><dd>{}</dd>)", label.empty() ? column : label, shown(data.value(column, Json())));
		}
		services += html(R"(<details class="card"><summary>{}</summary><dl>{}</dl></details>)", text(project, "projectName"), rows);
	}
	if (services.empty()) services = html(R"(<p class="note">データを登録しているサービスはまだありません。</p>)");
	return html(R"({}<section class="panel"><h2>データを登録しているサービス</h2>
<p class="note">Cernere に登録されているデータです。渡すデータを止めたいときは、<a href="/data-optout">サービスの権限</a>で変えられます。サービスが自分の中だけに持っているデータは、ここには出ません。</p>{}</section>)",
	            show_own_profile(desk), services);
}

// ── サービスの権限 ──

Json subject_of(const Desk& desk) { return Json{{"subjectKind", desk.field("subjectKind")}, {"subjectKey", desk.field("subjectKey")}}; }

Json consent_item(Desk& desk, const Json& subject) {
	for (const auto& item : desk.ask("consent", "list")) {
		if (text(item, "subjectKind") == text(subject, "subjectKind") && text(item, "subjectKey") == text(subject, "subjectKey")) return item;
	}
	throw AppError(404, "Service not found");
}

void act_on_permissions(Desk& desk, const std::string& operation) {
	if (operation == "decide") {
		Json payload = subject_of(desk);
		const Json declared = consent_item(desk, payload).value("signupFields", Json());
		payload["recommended"] = desk.fields("recommended");
		if (declared.is_object() && desk.field("revoked").empty()) payload["fields"] = signup_values(desk, declared);
		const Json saved = desk.ask("consent", "decide", payload);
		if (saved.contains("fieldErrors")) {
			desk.errors = saved.at("fieldErrors");
			throw AppError(422, "入力内容を確認してください。");
		}
		desk.say("保存しました。");
	} else if (operation == "revoke") {
		desk.ask("consent", "revoke", subject_of(desk));
		desk.say("利用を停止しました。");
	} else if (operation == "optout" || operation == "optin") {
		const auto service = desk.field("service"), category = desk.field("category");
		const bool out = operation == "optout";
		if (service == "core") {
			desk.ask("profile", out ? "optout" : "remove_optout", Json{{"serviceId", service}, {"categoryKey", category}});
		} else {
			desk.ask("managed_project", out ? "optout" : "remove_optout", Json{{"projectKey", service}, {"moduleKey", category}});
		}
		desk.say(out ? "書き込みを止め、登録されていたデータを消しました。" : "書き込みを許可しました。消したデータは戻りません。");
	} else {
		unknown_operation();
	}
}

Html consent_card(Desk& desk, const Json& item) {
	const auto revoked = text(item, "revokedAt"), decided = text(item, "decidedAt"), service = text(item, "serviceName");
	const bool sent = desk.sent("subjectKey") && desk.field("subjectKey") == text(item, "subjectKey") && desk.field("subjectKind") == text(item, "subjectKind");
	const auto chosen = desk.fields("recommended");
	// 入力の誤りは、送った欄のカードにだけ出す。
	const Html inputs = revoked.empty() && (sent || desk.errors.empty()) ? signup_inputs(desk, service, item.value("signupFields", Json())) : Html();
	const Html state = !revoked.empty() ? html("利用停止: {}", when(revoked)) : !decided.empty() ? html("確認: {}", when(decided)) : Html();
	return html(R"(<form class="card" data-form><h3>{}</h3><p class="note">{}</p>
<input type="hidden" name="subjectKind" value="{}"><input type="hidden" name="subjectKey" value="{}"><input type="hidden" name="revoked" value="{}">{}{}
<div class="actions">{}<button class="primary" name="do" value="decide">{}</button></div></form>)",
	            service, state, text(item, "subjectKind"), text(item, "subjectKey"), revoked, permissions(item.at("view"), sent && !desk.errors.empty() ? &chosen : nullptr), inputs,
	            revoked.empty() ? html(R"(<button class="danger" name="do" value="revoke" data-confirm="{} の利用を停止しますか？ このサービスへ渡す情報を止め、次にログインするときにもう一度確認します。">利用を停止</button>)", service)
	                            : Html(),
	            revoked.empty() ? "保存" : "許可して再開");
}

Html optout_row(const std::string& service, const std::string& category, const std::string& label, const std::string& held, const std::string& since) {
	const Html button = since.empty()
	    ? html(R"(<button class="danger" name="do" value="optout" data-confirm="「{}」のデータを消して、これからの書き込みも止めますか？ 消したデータは戻りません。">消して止める</button>)", label)
	    : html(R"(<button name="do" value="optin">書き込みを許可する</button>)");
	return html(R"(<form class="card row" data-form><div><strong>{}</strong><p class="note">{}</p>{}</div>
<input type="hidden" name="service" value="{}"><input type="hidden" name="category" value="{}">{}</form>)",
	            label, held, since.empty() ? Html() : html(R"(<p class="note red">停止中: {}</p>)", when(since)), service, category, button);
}

Html show_permissions(Desk& desk) {
	Html consents, projects;
	for (const auto& item : desk.ask("consent", "list")) consents += consent_card(desk, item);
	if (consents.empty()) consents = html(R"(<p class="note">権限を確認したサービスはまだありません。</p>)");

	std::map<std::pair<std::string, std::string>, std::string> stopped;
	for (const auto& entry : desk.ask("profile", "list_optouts")) stopped[{text(entry, "serviceId"), text(entry, "categoryKey")}] = text(entry, "optedOutAt");
	const auto since = [&stopped](const std::string& service, const std::string& category) {
		const auto found = stopped.find({service, category});
		return found == stopped.end() ? std::string() : found->second;
	};
	projects += optout_row("core", "personality", "Cernere のプロフィール", "役割、自己紹介、得意分野、趣味", since("core", "personality"));
	for (const auto& project : desk.ask("managed_project", "my_data_all")) {
		std::map<std::string, std::string> modules;
		for (const auto& [column, definition] : project.at("schema").items()) {
			const auto module = text(definition, "module"), label = text(definition, "description");
			auto& held = modules[module.empty() ? "default" : module];
			held += (held.empty() ? "" : "、") + (label.empty() ? column : label);
		}
		const auto key = text(project, "projectKey");
		for (const auto& [module, held] : modules) {
			projects += optout_row(key, module, text(project, "projectName") + (module == "default" ? "" : ": " + module), held, since(key, "module:" + module));
		}
	}
	return html(R"(<section class="panel"><h2>ログインしたサービスの権限</h2>
<p class="note">初めてログインしたときに確認した権限です。推奨は外せます。必須を外したいときは利用を停止してください。</p>{}</section>
<section class="panel"><h2>データの停止</h2><p class="note">サービスごとに、登録されているデータを消して、これからの書き込みを止められます。</p>{}</section>)",
	            consents, projects);
}

// ── 端末とログイン ──

void act_on_devices(Desk& desk, const std::string& operation) {
	if (operation == "delete_passkey") {
		desk.prove("passkey.delete", desk.field("id"));
		const auto reply = desk.api("passkey/delete", Json{{"id", desk.field("id")}});
		if (reply.status != 200) throw AppError(reply.status, text(reply.body, "error"));
		desk.say("パスキーを削除しました。");
	} else if (operation == "revoke") {
		desk.ask("device_session", "revoke", Json{{"deviceId", desk.field("deviceId")}});
		if (desk.member().device_id == desk.field("deviceId")) desk.result = Json{{"signedOut", true}};
		desk.say("端末をログアウトしました。");
	} else if (operation == "revoke_all") {
		desk.ask("device_session", "revoke_all");
		desk.result = Json{{"signedOut", true}};
	} else {
		unknown_operation();
	}
}

/** 押したときの動きは js/devices.js。 */
Html recovery_panel(Desk& desk) {
	const Json state = desk.api("passkey/recovery-code-status").body;
	const bool issued = truth(state, "hasActiveCode");
	Html pending;
	if (const Json waiting = state.value("pendingRecovery", Json()); waiting.is_object()) {
		pending = html(R"(<div class="notice bad" role="alert"><p>リカバリー QR による回復が始まっています ({} に完了)。心当たりがなければ取り消してください。</p>
<button class="danger" type="button" data-cancel-recovery="{}">回復を取り消す</button></div>)", when(text(waiting, "eligibleAt")), text(waiting, "requestId"));
	}
	return html(R"(<section class="panel"><h2>リカバリー QR</h2>{}
<p class="note">すべての端末をなくしたときに、この QR でアカウントを取り戻せます。取り戻しには 24 時間かかり、その間は今の端末から取り消せます。<strong>この画像を持つ人は、誰でも取り戻す手続きを始められます。</strong>印刷するか、端末とは別の場所に保存してください。</p>
{}<div data-recovery-qr></div><button class="primary" type="button" data-issue-recovery="{}">{}</button></section>)",
	            pending, issued ? html(R"(<p class="note">すでに発行済みです。作り直すと、前の QR は使えなくなります。</p>)") : Html(),
	            truth(state, "canIssueWithoutProof") ? "" : desk.member().id, issued ? "リカバリー QR を作り直す" : "リカバリー QR を作る");
}

Html pairing_panel() {
	return html(R"(<section class="panel" data-pairing><h2>別の端末を追加する</h2>
<p class="note">QR を出して、追加したい端末のカメラで読み取ってください。QR は 3 分で無効になります。他人に見せたり、写真を送ったりしないでください。</p>
<div data-pairing-qr></div><form data-pairing-approve hidden><p><strong data-pairing-device></strong> がパスキーを作りました。その端末に出ている 4 桁の番号を入れて承認してください。自分の端末でなければ拒否してください。</p>
<input name="code" inputmode="numeric" maxlength="4" pattern="[0-9]{}" autocomplete="one-time-code" aria-label="4 桁の番号" required>
<div class="actions"><button type="button" data-pairing-reject>拒否</button><button class="primary">承認する</button></div></form>
<p role="status" data-pairing-status></p><button class="primary" type="button" data-pairing-start>QR を表示する</button></section>)", "{4}");
}

Html show_devices(Desk& desk) {
	Html passkeys, sessions;
	for (const auto& key : desk.api("passkey/list").body.value("items", Json::array())) {
		const auto nickname = text(key, "nickname"), name = nickname.empty() ? "パスキー " + text(key, "credentialId").substr(0, 8) : nickname, used = text(key, "lastUsedAt");
		passkeys += html(R"(<form class="card row" data-form><div><strong>{}</strong>{}<p class="note">追加 {}{}</p></div>
<input type="hidden" name="id" value="{}"><button class="danger" name="do" value="delete_passkey" data-confirm="「{}」を削除しますか？">削除</button></form>)",
		                 name, truth(key, "backedUp") ? html(R"( <span class="badge green">同期</span>)") : Html(), when(text(key, "createdAt")),
		                 used.empty() ? Html() : html(" / 最終使用 {}", when(used)), text(key, "id"), name);
	}
	const Json devices = desk.ask("device_session", "list");
	for (const auto& device : devices.at("devices")) {
		const auto id = text(device, "deviceId");
		sessions += html(R"(<form class="card row" data-form><div><strong>{}{}</strong><p class="note">登録 {} / 最終利用 {} / 期限 {}</p></div>
<input type="hidden" name="deviceId" value="{}"><button name="do" value="revoke">ログアウト</button></form>)",
		                 text(device, "clientKind") == "browser" ? "ブラウザ" : "アプリ", desk.member().device_id == id ? " (この端末)" : "", when(text(device, "createdAt")),
		                 when(text(device, "lastUsedAt")), when(text(device, "expiresAt")), id);
	}
	if (sessions.empty()) sessions = html(R"(<p class="note">ログインを保持している端末はありません。</p>)");
	return html(R"(<section class="panel"><h2>パスキー</h2><p class="note">この端末の生体認証や PIN、セキュリティキーでログインできます。端末ごとに 1 つ追加してください。</p>{}
<form data-add-passkey="{}" class="row"><input name="nickname" maxlength="80" aria-label="パスキーの名前" placeholder="名前 (任意)。例: 自宅の PC"><button class="primary">この端末のパスキーを追加</button></form></section>
{}{}<section class="panel"><h2>ログイン中の端末</h2><p class="note">ログアウトさせても、パスキーは消えません。</p>{}
<form data-form><button class="danger" name="do" value="revoke_all" data-confirm="すべての端末からログアウトしますか？">すべての端末からログアウト</button></form></section>)",
	            passkeys, passkeys.empty() ? "" : desk.member().id, pairing_panel(), recovery_panel(desk), sessions);
}

// ── ログイン履歴 ──

void act_on_logins(Desk&, const std::string&) { unknown_operation(); }

Html show_logins(Desk& desk) {
	const auto before = desk.at("before");
	Json asked{{"only", "login"}};
	if (!before.empty()) asked["before"] = before;
	const Json found = desk.ask("security_event", "list", asked);
	Html rows;
	for (const auto& event : found.at("events")) {
		const auto device = text(event.at("detail"), "device"), ip = text(event, "ip");
		rows += html(R"(<li><div><strong>{}</strong>{}<p class="note">IP: {}</p></div><span class="note">{}</span></li>)", device.empty() || device == "Unknown device" ? "端末不明" : device,
		             text(event, "kind") == "recovery.completed" ? html(R"( <span class="badge blue">回復</span>)") : Html(), ip.empty() ? "記録なし" : ip, when(text(event, "createdAt")));
	}
	const Html newest = before.empty() ? Html() : html(R"(<a class="button" href="/login-history">最新に戻る</a>)");
	const Html older = truth(found, "more") ? html(R"(<a class="button" href="{}">前の記録を見る</a>)", Link("/login-history?before=" + text(found.at("events").back(), "id"))) : Html();
	return html(R"(<section class="panel"><p class="note">パスキーでログインするたびに残ります。ログインしたままで開き直したときと、はじめて登録したときは残りません。IP アドレスが「記録なし」なのは、残し始める前か、接続元を確かめられなかったログインです。心当たりのないログインがあれば、<a href="/devices">端末とログイン</a>で端末をログアウトさせ、覚えのないパスキーを削除してください。</p>{}{}</section>)",
	            rows.empty() ? html(R"(<p>{}</p>)", before.empty() ? "ログインの記録はまだありません。" : "これより前の記録はありません。") : html(R"(<ul class="log">{}</ul>)", rows),
	            newest.empty() && older.empty() ? Html() : html(R"(<div class="actions">{}{}</div>)", newest, older));
}

// ── 利用の許可 ──

void act_on_access(Desk& desk, const std::string& operation) {
	if (operation == "apply") desk.ask("user_access", "apply", Json{{"purpose", desk.field("purpose")}});
	else if (operation == "withdraw") desk.ask("user_access", "withdraw");
	else unknown_operation();
	desk.say(operation == "apply" ? "申請しました。管理者が確認するまでお待ちください。" : "申請を取り下げました。");
}

Html show_access(Desk& desk) {
	const Json access = desk.ask("user_access", "status");
	const auto status = text(access, "status");
	if (status == "active") return html(R"(<section class="panel"><p>利用が許可されています。</p></section>)");
	if (status == "locked") return html(R"(<section class="panel"><p class="red">このアカウントは停止されています。心当たりがない場合は運用者に連絡してください。</p></section>)");
	const Json request = access.value("request", Json());
	if (text(request, "state") == "open") {
		return html(R"(<section class="panel"><h2>管理者の許可を待っています</h2><p class="note">{} に申請しました。</p><p class="quote">{}</p>
<form data-form><button name="do" value="withdraw">申請を取り下げる</button></form></section>)", when(text(request, "createdAt")), text(request, "purpose"));
	}
	return html(R"(<section class="panel"><h2>利用の申請</h2>
<p class="note">管理者が許可するまでは、自分のプロフィールと、端末とログインだけが使えます。どのサービスを何のために使いたいかを書いて申請してください。</p>{}
<form data-form><textarea name="purpose" rows="4" maxlength="500" required aria-label="使いたいサービスと目的" placeholder="例: ○○ の授業で Actio を使うため。担当は △△"></textarea>
<button class="primary" name="do" value="apply">利用を申請する</button></form></section>)",
	            text(request, "state") == "rejected" ? html(R"(<p class="note red">前回の申請は許可されませんでした。</p>)") : Html());
}

// ── はじめの設定 ──

void act_on_onboarding(Desk& desk, const std::string& operation) {
	if (operation != "name") unknown_operation();
	act_on_own_data(desk, operation);
}

Html show_onboarding(Desk& desk) {
	const auto asked = desk.at("return");
	const std::string next = asked.starts_with('/') && !asked.starts_with("//") && !asked.starts_with("/\\") ? asked : "/";
	return html(R"({}{}<section class="panel"><a class="button primary" href="{}" data-leave>次へ進む</a><p class="note">リカバリー QR と別の端末の追加は、あとから「端末とログイン」でもできます。</p></section>)",
	            recovery_panel(desk), pairing_panel(), Link(next));
}

} // namespace

const Page own_data_page{"/", "自分のデータ", Page::For::member, false, false, false, show_own_data, act_on_own_data};
const Page own_profile_page{"/profile", "自分のデータ", Page::For::member, true, false, false, show_own_profile, act_on_own_data};
const Page permissions_page{"/data-optout", "サービスの権限", Page::For::member, false, false, false, show_permissions, act_on_permissions};
const Page devices_page{"/devices", "端末とログイン", Page::For::member, true, false, false, show_devices, act_on_devices};
const Page logins_page{"/login-history", "ログイン履歴", Page::For::member, true, false, false, show_logins, act_on_logins};
const Page access_page{"/access", "利用の許可", Page::For::member, true, false, true, show_access, act_on_access};
const Page onboarding_page{"/onboarding", "はじめの設定", Page::For::member, true, false, true, show_onboarding, act_on_onboarding};

} // namespace cr::app::screens

// Domain: native-live-verification
// ログインしたあとの画面を、ブラウザで人の手順のとおりに確かめる: メニュー、サービスのトークン、自分のデータ、組織、利用の許可、回復リンク、
// Concordia の初回設定。結果は、画面の文字だけでなく、DB とサービスに届くものでも見る。

#include "journey.hpp"
#include "lapilli/test/check.hpp"

using namespace cr;
using namespace cr::test;

namespace {

Account sign_up_admin(Device& device, const std::string& label) {
	auto person = sign_up(device, label);
	site().db.query("UPDATE users SET role = 'admin' WHERE id = $1", {person.id});
	return person;
}

void visit(Device& device, const std::string& path, const std::string& expected) {
	device.open(site().address + path);
	device.wait_text(expected);
}

std::string one(const std::string& sql, const std::vector<std::optional<std::string>>& values) {
	const auto rows = site().db.query(sql, values);
	return rows.empty() ? std::string("(none)") : rows.rows[0][0].value_or("(null)");
}

/** サービスとして、発行された値でログインできるか。 */
bool service_can_login(const std::string& id, const std::string& secret) {
	portus::FetchRequest request;
	request.method = "POST";
	request.headers = {{"Content-Type", "application/json"}};
	request.body = Json{{"grant_type", "project_credentials"}, {"client_id", id}, {"client_secret", secret}}.dump();
	return portus::fetch(site().server + "/api/auth/login", request).status == 200;
}

struct Issued {
	std::string id, secret;
};
/** 画面に出たばかりの Client ID と Client Secret。 */
Issued read_issued(Device& device, const std::string& previous = {}) {
	const std::string shown = "[...document.querySelectorAll('.secret [data-copy]')].map(item => item.dataset.copy)";
	device.wait(shown + ".length === 2 && " + shown + "[1] !== " + Device::quoted(previous));
	const auto values = device.run(shown);
	return {values.at(0).get<std::string>(), values.at(1).get<std::string>()};
}

} // namespace

LAPILLI_TEST("メニュー: 管理者のメニューは管理者にだけ出て、アドレスを直に開いても使えない") {
	Device device(site().browser, service_pages());
	const auto person = sign_up(device, "いっぱん 一子");
	visit(device, "/", "データを登録しているサービス");
	LAPILLI_CHECK(!device.offers("サービスのトークン") && !device.offers("利用者の審査"));
	device.picture_of_screen("general-data");
	visit(device, "/admin/services", "管理者だけが使えます");
	LAPILLI_CHECK(!device.shows("登録したサービス"));
	site().db.query("UPDATE users SET role = 'admin' WHERE id = $1", {person.id});
	visit(device, "/", "データを登録しているサービス");
	device.press("サービスのトークン");
	device.wait_text("登録したサービス");
	LAPILLI_CHECK_EQ(device.address(), site().address + "/admin/services");
	device.picture_of_screen("admin-services");
	// 戻るボタンで、前の画面に戻る。
	device.run("history.back()");
	device.wait_text("データを登録しているサービス");
}

LAPILLI_TEST("サービスのトークン: 登録して受け取り、作り直すと前のものが使えなくなり、止められる") {
	Device device(site().browser, service_pages());
	sign_up_admin(device, "かんり 二郎");
	const std::string key = "journey_" + portus::uuidv4().substr(0, 8);
	visit(device, "/admin/services", "登録したサービス");
	device.type("#definition", "{ これは JSON ではない");
	device.press("登録して発行する");
	device.wait_text("JSON として読めません");
	device.type("#definition", Json{{"project", {{"key", key}, {"name", "Made " + key}, {"description", "journey"}}}, {"user_data", {{"columns", Json::object()}}}}.dump());
	device.press("登録して発行する");
	const auto first = read_issued(device);
	device.picture_of_screen("admin-token-issued");
	LAPILLI_CHECK(service_can_login(first.id, first.secret));
	// 1 回だけ見せる。
	visit(device, "/admin/services?key=" + key, "ログインの戻り先");
	device.picture_of_screen("admin-service");
	LAPILLI_CHECK(!device.shows(first.secret));
	device.type("#origins", service + "/\n" + service);
	device.press("保存");
	device.wait_text("保存しました");
	LAPILLI_CHECK_EQ(one("SELECT schema_definition->>'composite_origins' FROM managed_projects WHERE key = $1", {key}), Json::array({service}).dump());
	const int uses = device.passkey_uses();
	device.press("トークンを作り直す");
	const auto second = read_issued(device, first.secret);
	LAPILLI_CHECK(device.passkey_uses() > uses); // もう一度パスキーで確かめている
	LAPILLI_CHECK(!service_can_login(first.id, first.secret) && service_can_login(second.id, second.secret));
	device.press("止める");
	device.wait_text("このサービスは止まっています");
	LAPILLI_CHECK(!service_can_login(second.id, second.secret));
}

LAPILLI_TEST("自分のデータ: 名前とプロフィールを直し、見せる項目を選び、書き込みを止められる") {
	Device device(site().browser, service_pages());
	const auto person = sign_up(device, "でーた 三子");
	visit(device, "/", "プロフィール");
	const std::string name = "<b>なまえ</b> & \"三子\"";
	device.type("#displayName", name);
	device.press("保存");
	device.wait_text("表示名を保存しました");
	LAPILLI_CHECK_EQ(one("SELECT display_name FROM users WHERE id = $1", {person.id}), name);
	LAPILLI_CHECK(device.shows(name)); // 記号は文字のまま出る
	device.type("#bio", "1 行目\n2 行目");
	device.type("#expertise", "C++, 描画,, ");
	device.run("for (const box of document.querySelectorAll('[name=public]')) box.checked = box.value === 'bio'");
	device.run("document.querySelector('#bio').form.querySelector('button').click()");
	device.wait("document.querySelector('.notice.good')?.innerText === '保存しました。'");
	visit(device, "/profile", "プロフィール");
	LAPILLI_CHECK_EQ(device.run("document.querySelector('#bio').value").get<std::string>(), std::string("1 行目\n2 行目"));
	LAPILLI_CHECK_EQ(device.run("document.querySelector('#expertise').value").get<std::string>(), std::string("C++, 描画"));
	LAPILLI_CHECK(device.run("document.querySelector('[name=public][value=bio]').checked && !document.querySelector('[name=public][value=hobbies]').checked") == true);
	visit(device, "/data-optout", "データの停止");
	device.press("消して止める");
	device.wait_text("書き込みを止め");
	device.press("書き込みを許可する");
	device.wait_text("書き込みを許可しました");
	visit(device, "/profile", "プロフィール");
	LAPILLI_CHECK_EQ(device.run("document.querySelector('#bio').value").get<std::string>(), std::string());
}

LAPILLI_TEST("サービスの権限: 許可したサービスが並び、利用を止めると、次のログインでもう一度確かめる") {
	Device device(site().browser, service_pages());
	const auto person = sign_up(device, "けんげん 四郎");
	const ServiceLogin login;
	device.open(login.address("redirect_uri=" + encoded(service + "/back")));
	device.press("パスキーでログイン");
	answer_consent(device, "許可して続ける");
	device.wait("location.origin === " + Device::quoted(service));
	visit(device, "/data-optout", "Journey");
	device.picture_of_screen("general-permissions");
	const int uses = device.passkey_uses();
	device.press("利用を停止");
	device.wait_text("利用を停止しました");
	LAPILLI_CHECK(device.passkey_uses() > uses);
	const ServiceLogin again;
	device.open(again.address("redirect_uri=" + encoded(service + "/back")));
	device.press("パスキーでログイン");
	device.wait("location.pathname === '/consent'");
}

namespace {

/** 設定が指す組織。Concordia の本人の組織と、GLab の組織を兼ねる。 */
void make_shared_organization(const std::string& creator) {
	site().db.query("INSERT INTO organizations (id, name, slug, description, created_by) VALUES ($1, 'Owners', 'journey-owners', '', $2) ON CONFLICT (id) DO NOTHING",
	                {env_or_empty("CR_JOURNEY_ORGANIZATION"), creator});
}

} // namespace

LAPILLI_TEST("組織: 作り、さがして加え、役割を変え、外し、消せる") {
	Device boss(site().browser, service_pages()), guest(site().browser, service_pages());
	sign_up_admin(boss, "おさ 五郎");
	const auto member = sign_up(guest, "なかま 六子");
	const std::string slug = "journey-" + portus::uuidv4().substr(0, 8);
	visit(boss, "/organizations", "組織を作る");
	boss.type("#name", "組織 " + slug);
	boss.type("#slug", slug);
	boss.press("作る");
	boss.wait("location.search.startsWith('?id=')");
	boss.wait_text("メンバーを追加する");
	boss.type("[name=query]", member.name);
	boss.press("さがす");
	boss.press("追加");
	boss.wait_text("メンバーを追加しました");
	boss.picture_of_screen("organization");
	const std::string role = "SELECT m.role FROM organization_members m JOIN organizations o ON o.id = m.organization_id WHERE o.slug = $1 AND m.user_id = $2";
	LAPILLI_CHECK_EQ(one(role, {slug, member.id}), std::string("member"));
	visit(guest, "/organizations", "組織 " + slug);
	guest.press("組織 " + slug);
	guest.wait_text(member.name);
	LAPILLI_CHECK(!guest.shows("メンバーを追加する") && !guest.shows("組織の設定"));
	boss.run("(form => { form.elements.role.value = 'leader'; form.querySelector('[value=role]').click(); })([...document.querySelectorAll('form')].find(form => form.elements.userId?.value === " + Device::quoted(member.id) + " && form.querySelector('[value=role]')))");
	boss.wait_text("役割を変えました");
	LAPILLI_CHECK_EQ(one(role, {slug, member.id}), std::string("leader"));
	boss.press("外す");
	boss.wait_text("メンバーを外しました");
	LAPILLI_CHECK_EQ(one(role, {slug, member.id}), std::string("(none)"));
	boss.press("組織を削除");
	boss.wait("location.pathname === '/organizations' && !location.search");
	LAPILLI_CHECK_EQ(one("SELECT slug FROM organizations WHERE slug = $1", {slug}), std::string("(none)"));
}

LAPILLI_TEST("組織: GLab の組織でだけ、入会と OB を記録でき、自分の区分は変えられない") {
	Device boss(site().browser, service_pages()), guest(site().browser, service_pages());
	const auto admin = sign_up_admin(boss, "かんり 十四");
	const auto member = sign_up(guest, "せいと 十五");
	const auto organization = env_or_empty("CR_JOURNEY_ORGANIZATION");
	make_shared_organization(admin.id);
	const std::string join = "INSERT INTO organization_members (organization_id, user_id, role) VALUES ($1, $2, $3) ON CONFLICT DO NOTHING";
	site().db.query(join, {organization, admin.id, "owner"});
	site().db.query(join, {organization, member.id, "member"});
	const auto press = [&](const std::string& operation) {
		const auto button = "[...document.querySelectorAll('form')].filter(form => form.elements.userId?.value === " + Device::quoted(member.id) + ").map(form => form.querySelector('[value=" + operation + "]')).find(Boolean)";
		boss.wait("!!" + button);
		boss.run(button + ".click()");
	};
	const std::string status = "SELECT status FROM glab_memberships WHERE organization_id = $1 AND user_id = $2";
	visit(boss, "/organizations?id=" + organization, "GLab の在籍と GitHub");
	LAPILLI_CHECK(boss.shows("記録だけを行います") && !boss.shows("GitHub と照合する"));
	LAPILLI_CHECK_EQ(boss.run("[...document.querySelectorAll('form')].filter(form => form.elements.userId?.value === " + Device::quoted(admin.id) + " && form.querySelector('button')).length"), 0);
	press("glab-join");
	boss.wait_text("入会を記録しました");
	LAPILLI_CHECK_EQ(one(status, {organization, member.id}), std::string("student"));
	press("glab-graduate");
	boss.wait_text("OB にしました");
	LAPILLI_CHECK_EQ(one(status, {organization, member.id}), std::string("alumni"));
	boss.picture_of_screen("organization-glab");
	visit(guest, "/organizations?id=" + organization, member.name);
	LAPILLI_CHECK(!guest.shows("GLab の在籍と GitHub"));
}

LAPILLI_TEST("利用の許可: 申請を管理者が許可すると使え、止めるとログアウトになる") {
	Device boss(site().browser, service_pages()), newcomer(site().browser, service_pages());
	sign_up_admin(boss, "かんり 七子");
	const auto person = sign_up(newcomer, "しんじん 八郎", false);
	visit(newcomer, "/", "利用の申請");
	newcomer.picture_of_screen("waiting-access");
	LAPILLI_CHECK(!newcomer.offers("組織"));
	newcomer.type("[name=purpose]", "授業で使うため " + person.id);
	newcomer.press("利用を申請する");
	newcomer.wait_text("管理者の許可を待っています");
	const auto decide = [&](const std::string& operation) {
		boss.run("[...document.querySelectorAll('form')].find(form => form.elements.userId?.value === " + Device::quoted(person.id) + ").querySelector('[value=" + operation + "]').click()");
		boss.wait_text("保存しました");
	};
	visit(boss, "/admin/access", "授業で使うため " + person.id);
	boss.picture_of_screen("admin-review");
	decide("approve");
	LAPILLI_CHECK_EQ(one("SELECT access_status FROM users WHERE id = $1", {person.id}), std::string("active"));
	// 許可の状態が変わると、前のログインは切れる。
	newcomer.open(site().address + "/");
	sign_in(newcomer);
	newcomer.wait_text("データを登録しているサービス");
	visit(boss, "/admin/access?status=active", person.name);
	decide("lock");
	newcomer.open(site().address + "/");
	newcomer.wait("location.pathname === '/login' || document.body.innerText.includes('このアカウントは停止されています')");
}

LAPILLI_TEST("回復リンク: 管理者が画面で出したリンクで、本人が新しいパスキーを作れる") {
	Device boss(site().browser, service_pages()), lost(site().browser, service_pages()), fresh(site().browser, service_pages());
	sign_up_admin(boss, "かんり 九郎");
	const auto person = sign_up(lost, "なくした 十郎");
	visit(boss, "/admin/access?status=active", person.name);
	boss.run("[...document.querySelectorAll('form')].find(form => form.elements.userId?.value === " + Device::quoted(person.id) + ").querySelector('[value=issue_recovery]').click()");
	boss.wait("document.querySelector('.secret [data-copy]')");
	const auto link = boss.run("document.querySelector('.secret [data-copy]').dataset.copy").get<std::string>();
	LAPILLI_CHECK(link.starts_with(site().address + "/recover#token="));
	fresh.open(link);
	fresh.press("新しいパスキーを登録");
	fresh.wait_text("以前のセッションを失効しました");
	fresh.press("ログインへ");
	sign_in(fresh);
	expect_signed_in(fresh, person.name);
	lost.open(site().address + "/profile");
	lost.wait("location.pathname === '/login'");
}

LAPILLI_TEST("ログインしていない人が OIDC から来ると、ログインのあと、元の確認に戻る") {
	Device device(site().browser, service_pages());
	const auto person = sign_up(device, "とちゅう 十一");
	sign_out(device);
	device.open(site().address + "/oidc/authorize?response_type=code&client_id=journey-oidc&scope=openid&state=late&nonce=n&redirect_uri=" + encoded(service + "/oidc") + "&code_challenge=" +
	            lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw("verifier-verifier-verifier-verifier-verifier")) + "&code_challenge_method=S256");
	sign_in(device);
	device.wait("location.pathname === '/oidc/consent'");
	device.wait_text("Journey OIDC");
	device.picture_of_screen("oidc-consent");
	device.press("許可する");
	device.wait("location.origin === " + Device::quoted(service));
	LAPILLI_CHECK(!returned(device, "code").empty() && returned(device, "state") == "late");
}

LAPILLI_TEST("ログイン履歴: ログインするたびに、時刻と端末と接続元が残り、メニューから見られる") {
	const std::string address = "198.51.100.23";
	site().browser.added_by_proxy = {{"CF-Connecting-IP", address}};
	Device device(site().browser, service_pages());
	const auto person = sign_up(device, "りれき 十三");
	visit(device, "/login-history", "ログインの記録はまだありません");
	const std::string entries = "document.querySelectorAll('.log li').length";
	for (int times = 1; times <= 2; ++times) {
		sign_out(device);
		sign_in(device);
		visit(device, "/", "データを登録しているサービス");
		device.press("ログイン履歴");
		device.wait("location.pathname === '/login-history' && " + entries + " === " + std::to_string(times));
	}
	LAPILLI_CHECK(device.shows("Chrome") && device.shows("IP: " + address));
	LAPILLI_CHECK_EQ(device.run("document.querySelector('.log time').textContent.startsWith(String(new Date().getFullYear()))").get<bool>(), true);
	// 長く使った人の見え方。端末の名前は、ログインのときに残す物と同じ形。
	site().db.query("INSERT INTO security_events(id,user_id,kind,severity,ip,detail,created_at) SELECT gen_random_uuid(),$1,CASE WHEN n=5 THEN 'recovery.completed' ELSE 'session.new' END,'normal',"
	                "CASE WHEN n>9 THEN NULL WHEN n%3=0 THEN '2001:db8:85a3:1234:5678:8a2e:370:7334' ELSE '203.0.113.'||n END,"
	                "jsonb_build_object('device',(ARRAY['Chrome / Windows','Safari / iPhone','Chrome / Android','Unknown device'])[1+n%4]),now()-n*interval '19 hours' FROM generate_series(1,60) n",
	                {person.id});
	visit(device, "/login-history", "前の記録を見る");
	device.picture_of_screen("general-login-history");
	device.picture_of_screen("general-login-history-phone", 390);
	device.press("前の記録を見る");
	device.wait(entries + " === 12");
	device.press("最新に戻る");
	device.wait(entries + " === 50");
	site().browser.added_by_proxy.clear();
}

LAPILLI_TEST("使わなくなったアドレスは、今の画面へ移るか、無いことを伝える") {
	Device device(site().browser, service_pages());
	sign_up(device, "ふるい 十二");
	for (const std::string path : {"/security", "/passkeys/register"}) {
		device.open(site().address + path);
		device.wait("location.pathname === '/devices'");
		device.wait_text("リカバリー QR");
		device.picture_of_screen("general-devices");
	}
	for (const std::string path : {"/checkin?gateway=x", "/federate/approve", "/enterprise", "/admin/workloads", "/nothing"}) visit(device, path, "この画面はありません");
	device.press("Cernere を開く");
	device.wait_text("データを登録しているサービス");
}

// ── Concordia の初回設定 ──

namespace {

/** 本人用の管理画面の代わり。Cernere を別の窓で開き、届いた認可を覚えて、決めておいた返事をする。 */
std::map<std::string, std::string> owner_pages(bool accept) {
	const std::string site_address = site().address, receiver = env_or_empty("CR_JOURNEY_RECEIVER");
	return {{receiver, "<!doctype html><title>owner</title><button onclick=\"window.open('" + site_address + "/settings/concordia-approval')\">Cernere を開く</button><script>window.grants=[];" +
	                       "addEventListener('message',event=>{if(event.origin!=='" + site_address + "')return;const port=event.ports[0],{id,site}=event.data;" +
	                       "port.onmessage=({data})=>{grants.push(data);port.postMessage({type:'result',id:data.id,site,op:data.op,status:" + (accept ? "200" : "409") +
	                       ",result:data.op.startsWith('authorize')?{authorized:true}:{saved:true,bound:true}})};port.postMessage({type:'ready',id,site})})</script>"}};
}

int issued_grants() { return std::stoi(one("SELECT count(*)::text FROM security_events WHERE user_id = $1 AND kind = 'settings.concordia.issued'", {env_or_empty("CR_JOURNEY_OWNER")})); }

/** 設定で決めた本人に、回復リンクで新しいパスキーを持たせる。戻り値は、これまでに出た認可の数。 */
int become_owner(Device& device) {
	const auto owner = env_or_empty("CR_JOURNEY_OWNER"), organization = env_or_empty("CR_JOURNEY_ORGANIZATION"), issuer = portus::uuidv4();
	const auto token = lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32));
	auto& db = site().db;
	db.query("INSERT INTO users (id, login, display_name, role, access_status) VALUES ($1, 'journey-owner', 'ほんにん 十三', 'admin', 'active') ON CONFLICT (id) DO NOTHING", {owner});
	db.query("INSERT INTO users (id, login, display_name, role, access_status) VALUES ($1, $2, 'Issuer', 'admin', 'active')", {issuer, "journey-" + issuer});
	make_shared_organization(owner);
	db.query("INSERT INTO organization_members (organization_id, user_id, role) VALUES ($1, $2, 'owner') ON CONFLICT DO NOTHING", {organization, owner});
	db.query("INSERT INTO registration_grants (id, purpose, subject_user_id, created_by_user_id, revoke_all_existing_passkeys, token_hash, expires_at, target_auth_epoch, issuer_auth_epoch, issuer_mfa_revision) "
	         "SELECT $1, 'recover_user', u.id, a.id, true, $4, now() + interval '15 minutes', u.auth_epoch, a.auth_epoch, a.mfa_revision FROM users u, users a WHERE u.id = $2 AND a.id = $3",
	         {portus::uuidv4(), owner, issuer, lapilli::crypto::sha256_hex(token)});
	device.open(site().address + "/recover#token=" + token);
	device.press("新しいパスキーを登録");
	device.wait_text("以前のセッションを失効しました");
	device.press("ログインへ");
	sign_in(device);
	device.wait_text("ほんにん 十三");
	return issued_grants();
}

} // namespace

LAPILLI_TEST("Concordia: 本人が、管理画面から開いた窓で 2 回パスキーを使うと、認可が 1 回ずつ届く") {
	Device device(site().browser, owner_pages(true));
	const int before = become_owner(device);
	device.open(env_or_empty("CR_JOURNEY_RECEIVER"));
	device.press("Cernere を開く");
	device.to_new_window();
	device.wait_text("1 / 2");
	device.picture_of_screen("concordia-1");
	device.tap("パスキーで初回設定を許可");
	device.wait_text("2 / 2");
	device.picture_of_screen("concordia-2");
	device.tap("パスキーで org を保存");
	device.wait_text("保存を確認しました");
	LAPILLI_CHECK_EQ(issued_grants(), before + 2);
	const auto address = device.address();
	device.to_first_window();
	const auto grants = device.run("grants");
	LAPILLI_CHECK_EQ(grants.size(), 2u);
	LAPILLI_CHECK(grants.at(0).at("op") == "authorize-concordia-mode" && grants.at(1).at("op") == "bind-concordia-mode");
	LAPILLI_CHECK(grants.at(0).at("token") != grants.at(1).at("token") && grants.at(1).at("token").get<std::string>().starts_with("v4.public."));
	LAPILLI_CHECK_EQ(address, site().address + "/settings/concordia-approval");
}

LAPILLI_TEST("Concordia: 管理画面が受け取らなければ、そこで止まり、送り直さない") {
	Device device(site().browser, owner_pages(false));
	const int before = become_owner(device);
	device.open(env_or_empty("CR_JOURNEY_RECEIVER"));
	device.press("Cernere を開く");
	device.to_new_window();
	device.tap("パスキーで初回設定を許可");
	device.wait_text("受理結果を確認できません");
	LAPILLI_CHECK(!device.offers("パスキーで org を保存") && !device.offers("パスキーで初回設定を許可"));
	LAPILLI_CHECK_EQ(issued_grants(), before + 1);
}

LAPILLI_TEST("Concordia: 直に開いた窓と、管理者でない人には、操作を出さない") {
	Device owner(site().browser, owner_pages(true)), other(site().browser, service_pages());
	become_owner(owner);
	visit(owner, "/settings/concordia-approval", "本人用の管理画面から開いてください");
	LAPILLI_CHECK(!owner.offers("パスキーで初回設定を許可"));
	sign_up(other, "ほかの 十四");
	visit(other, "/settings/concordia-approval", "管理者だけが使えます");
}

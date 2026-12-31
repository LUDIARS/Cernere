// Domain: native-live-verification
// ログインの道のりを、ブラウザで人の手順のとおりに確かめる。画面を作る側が変わっても、同じ試験をそのまま使う。
// 確かめるのは、アドレス・押すボタンの文字・結果 (DB、サービスに届くもの、パスキーを使った回数)。画面の作り (HTML の形) は見ない。

#include "journey.hpp"
#include "lapilli/test/check.hpp"

using namespace cr;
using namespace cr::test;

LAPILLI_TEST("新しい人は、名前とパスキーだけで登録でき、許可を待つ") {
	Device device(site().browser, service_pages());
	const auto person = sign_up(device, "はじめ 一郎", false);
	LAPILLI_CHECK_EQ(device.passkeys(), 1u);
	const auto rows = site().db.query("SELECT access_status, registration_origin, (SELECT count(*) FROM passkeys p WHERE p.user_id = u.id)::text FROM users u WHERE id = $1", {person.id});
	LAPILLI_CHECK_EQ(*rows.rows[0][0], "pending");
	LAPILLI_CHECK_EQ(*rows.rows[0][1], "outside_venue");
	LAPILLI_CHECK_EQ(*rows.rows[0][2], "1");
	// 許可待ちの間は、申請の画面へ案内する。
	device.open(site().address + "/");
	device.wait_text("利用を申請する");
}

LAPILLI_TEST("前に登録したパスキーで、もう一度ログインできる") {
	Device device(site().browser, service_pages());
	const auto person = sign_up(device, "もどる 二郎");
	sign_out(device);
	const int before = device.passkey_uses();
	// 一度使ったブラウザでは、最初からパスキーのボタンが出る。
	device.press("パスキーでログイン");
	device.wait("location.pathname !== '/login'");
	expect_signed_in(device, person.name);
	LAPILLI_CHECK(device.passkey_uses() > before);
	LAPILLI_CHECK_EQ(device.passkeys(), 1u);
}

LAPILLI_TEST("ログインは、開き直しても続き、資格は画面の保存場所に残らない") {
	Device device(site().browser, service_pages());
	const auto person = sign_up(device, "つづく 三郎");
	const int before = device.passkey_uses();
	for (int i = 0; i < 3; ++i) expect_signed_in(device, person.name);
	LAPILLI_CHECK_EQ(device.passkey_uses(), before);
	// 端末の鍵は、画面の JavaScript からは見えない。
	LAPILLI_CHECK(!device.run("document.cookie").get<std::string>().contains("device"));
	sign_out(device);
	device.open(site().address + "/profile");
	device.wait("location.pathname === '/login'");
}

LAPILLI_TEST("サービスからのログイン: 権限を確認すると、code と state を持って戻る") {
	Device device(site().browser, service_pages());
	const auto person = sign_up(device, "サービス 四郎");
	const ServiceLogin login;
	device.open(login.address("redirect_uri=" + encoded(service + "/back?from=cernere")));
	device.press("パスキーでログイン");
	device.wait("location.pathname === '/consent'");
	device.wait_text("Journey");
	device.picture_of_screen("consent");
	answer_consent(device, "許可して続ける");
	device.wait("location.origin === " + Device::quoted(service));
	LAPILLI_CHECK_EQ(returned(device, "from"), "cernere");
	LAPILLI_CHECK_EQ(returned(device, "state"), login.state);
	LAPILLI_CHECK_EQ(login.redeem(returned(device, "code")), person.id);
	// 同じ code は 2 度使えない。
	LAPILLI_CHECK(login.redeem(returned(device, "code")) != person.id);

	// 2 度目は権限を聞かれない。Cernere からログアウトした後でも、パスキーだけで戻る。
	sign_out(device);
	const ServiceLogin again;
	device.open(again.address("redirect_uri=" + encoded(service + "/back")));
	device.press("パスキーでログイン");
	device.wait("location.origin === " + Device::quoted(service));
	LAPILLI_CHECK_EQ(returned(device, "state"), again.state);
	LAPILLI_CHECK_EQ(again.redeem(returned(device, "code")), person.id);
}

LAPILLI_TEST("サービスからのログイン: 許可しなければ、code を渡さない") {
	Device device(site().browser, service_pages());
	sign_up(device, "ことわる 五郎");
	const ServiceLogin login;
	device.open(login.address("redirect_uri=" + encoded(service + "/back")));
	device.press("パスキーでログイン");
	answer_consent(device, "許可しない");
	device.wait("location.origin === " + Device::quoted(service));
	LAPILLI_CHECK_EQ(returned(device, "code"), "");
	LAPILLI_CHECK_EQ(returned(device, "error"), "consent_denied");
}

LAPILLI_TEST("サービスからのログイン: 別の窓で開くと、開いた側へ知らせて閉じる") {
	Device device(site().browser, service_pages());
	const auto person = sign_up(device, "べつまど 六郎");
	site().db.query("DELETE FROM consent_decisions WHERE user_id = $1", {person.id});
	device.open(service + "/");
	const ServiceLogin login;
	device.run("setTimeout(() => window.open(" + Device::quoted(login.address("origin=" + encoded(service))) + ", 'login', 'popup'), 0), true");
	device.to_new_window();
	device.press("パスキーでログイン");
	answer_consent(device, "許可して続ける");
	device.to_first_window();
	device.wait("heard.some(message => message.data.type === 'cernere:auth')");
	const Json message = device.run("heard.find(message => message.data.type === 'cernere:auth')");
	LAPILLI_CHECK_EQ(message.at("origin").get<std::string>(), site().address);
	LAPILLI_CHECK_EQ(message.at("data").at("state").get<std::string>(), login.state);
	LAPILLI_CHECK_EQ(login.redeem(message.at("data").at("authCode").get<std::string>()), person.id);
}

LAPILLI_TEST("登録していない相手へは、ログインの結果を渡さない") {
	Device device(site().browser, service_pages());
	sign_up(device, "まもる 七子");
	const int before = device.passkey_uses();
	const ServiceLogin login;
	device.open(login.address("redirect_uri=" + encoded(stranger + "/steal")));
	if (device.offers("パスキーでログイン")) device.press("パスキーでログイン");
	device.wait_text("許可されていない");
	LAPILLI_CHECK(device.address().starts_with(site().address));
	LAPILLI_CHECK_EQ(device.passkey_uses(), before);
}

LAPILLI_TEST("OIDC のログイン: ログインして許可すると、サービスが本人を確かめられる") {
	Device device(site().browser, service_pages());
	const auto person = sign_up(device, "おーあい 八子");
	const std::string verifier = lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32));
	const std::string state = portus::uuidv4(), nonce = portus::uuidv4();
	device.open(site().address + "/oidc/authorize?response_type=code&client_id=journey-oidc&scope=" + encoded("openid profile") + "&redirect_uri=" + encoded(service + "/oidc") + "&state=" + state + "&nonce=" + nonce +
	            "&code_challenge=" + lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(verifier)) + "&code_challenge_method=S256");
	device.wait_text("Journey OIDC");
	device.press("許可する");
	device.wait("location.origin === " + Device::quoted(service));
	LAPILLI_CHECK_EQ(returned(device, "state"), state);

	portus::FetchRequest request;
	request.method = "POST";
	request.headers = {{"Content-Type", "application/x-www-form-urlencoded"}, {"Authorization", "Basic " + lapilli::crypto::base64_encode("journey-oidc:" + service_secret)}};
	request.body = "grant_type=authorization_code&code=" + encoded(returned(device, "code")) + "&redirect_uri=" + encoded(service + "/oidc") + "&code_verifier=" + verifier;
	const Json tokens = lapilli::json::parse(portus::fetch(site().server + "/oidc/token", request).body);
	const std::string id_token = tokens.at("id_token").get<std::string>();
	const auto first = id_token.find('.'), second = id_token.find('.', first + 1);
	const Json claims = lapilli::json::parse(lapilli::crypto::base64url_decode(id_token.substr(first + 1, second - first - 1)).value());
	LAPILLI_CHECK_EQ(claims.at("sub").get<std::string>(), person.id);
	LAPILLI_CHECK_EQ(claims.at("nonce").get<std::string>(), nonce);
}

LAPILLI_TEST("別の端末を、QR と 4 桁の番号で追加できる") {
	Device here(site().browser, service_pages()), there(site().browser, service_pages());
	const auto person = sign_up(here, "ついか 九郎");
	here.open(site().address + "/devices");
	here.press("QR を表示する");
	const auto qr = here.picture("QR");
	there.open(read_qr(there, qr));
	there.wait_text(person.name);
	there.press("パスキーを作って追加する");
	there.wait("/^[0-9]{4}$/m.test(document.body.innerText)");
	const auto number = there.run("document.body.innerText.match(/^[0-9]{4}$/m)[0]").get<std::string>();
	here.type("input[maxlength='4']", number);
	here.press("承認する");
	here.wait_text("追加しました");
	there.open(site().address + "/login");
	sign_in(there);
	expect_signed_in(there, person.name);
	// 元の端末は、そのまま使える。
	expect_signed_in(here, person.name);
}

LAPILLI_TEST("リカバリー QR で、別の端末から戻せる") {
	Device lost(site().browser, service_pages()), fresh(site().browser, service_pages());
	const auto person = sign_up(lost, "なくした 十子");
	lost.press("リカバリー QR を作る");
	const auto qr = lost.picture("リカバリー QR");
	fresh.open(site().address + "/recover/qr");
	fresh.choose_file("input[type=file]", "recovery.png", qr);
	fresh.press("新しいパスキーを作る");
	fresh.wait_text("24 時間待つ");
	// 24 時間たつまでは、終えられない。前の端末も、そのまま使える。
	fresh.press("回復を完了する");
	fresh.wait("document.querySelector('[role=alert]')");
	LAPILLI_CHECK(site().db.query("SELECT 1 FROM recovery_requests WHERE user_id = $1 AND completed_at IS NOT NULL", {person.id}).empty());
	expect_signed_in(lost, person.name);

	site().db.query("UPDATE recovery_requests SET eligible_at = now() - interval '1 minute' WHERE user_id = $1", {person.id});
	fresh.open(site().address + "/recover/qr");
	fresh.press("回復を完了する");
	fresh.wait("location.pathname === '/onboarding'");
	expect_signed_in(fresh, person.name);
	// 前の端末のログインは、使えなくなる。
	lost.open(site().address + "/profile");
	lost.wait("location.pathname === '/login'");
}

LAPILLI_TEST("管理者が出した復旧リンクで、新しいパスキーを作れる") {
	Device lost(site().browser, service_pages()), fresh(site().browser, service_pages());
	const auto person = sign_up(lost, "たすける 百子");
	auto& db = site().db;
	const auto admin = portus::uuidv4(), token = lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32));
	db.query("INSERT INTO users (id, login, display_name, role, access_status) VALUES ($1, $2, 'Recovery admin', 'admin', 'active')", {admin, "journey-" + admin});
	db.query("INSERT INTO registration_grants (id, purpose, subject_user_id, created_by_user_id, revoke_all_existing_passkeys, token_hash, expires_at, target_auth_epoch, issuer_auth_epoch, issuer_mfa_revision) "
	         "SELECT $1, 'recover_user', u.id, a.id, true, $4, now() + interval '15 minutes', u.auth_epoch, a.auth_epoch, a.mfa_revision FROM users u, users a WHERE u.id = $2 AND a.id = $3",
	         {portus::uuidv4(), person.id, admin, lapilli::crypto::sha256_hex(token)});
	fresh.open(site().address + "/recover#token=" + token);
	// 合言葉は、アドレスにも履歴にも残さない。
	fresh.wait("location.hash === ''");
	fresh.press("新しいパスキーを登録");
	fresh.wait_text("以前のセッションを失効しました");
	fresh.press("ログインへ");
	sign_in(fresh);
	expect_signed_in(fresh, person.name);
	lost.open(site().address + "/profile");
	lost.wait("location.pathname === '/login'");
}

// Domain: web-frontend
// @spec 画面の配信 / 2. 外側の HTML
#include "app/screen_doors.hpp"

#include <algorithm>
#include <array>
#include <string>

namespace cr::app::screens {

namespace {

using front::Request;
using portus::markup::hidden;
using portus::markup::Html;
using portus::markup::html;

/** このブラウザでパスキーを使ったことがあるか。見せるボタンを選ぶだけで、認証には使わない。 */
bool has_used_passkey(const Request& request) {
	const std::string cookies = "; " + front::header_or_empty(request, "cookie") + ";";
	return cookies.contains("; cernere_passkey_registered=1;");
}

Html help(bool phone_login) {
	const Html phone = phone_login ? html(R"(<h3>スマホから PC へ</h3><ol><li>PC のこの画面で「スマホでログイン」を押します。</li><li>PC に出た QR をスマホで読み、スマホのパスキーで確認します。</li><li>ログインしたら、「端末とログイン」で、この PC のパスキーを追加します。</li></ol>)")
	                               : Html();
	return html(R"(<details class="help"><summary>ヘルプ</summary><p>はじめて使う場合は、新規アカウントを登録します。すでにアカウントがある場合は、パスキーでログインします。</p>
<h3>PC からスマホへ</h3><ol><li>ログイン済みの PC で「端末とログイン」を開き、「別の端末を追加する」で QR を出します。</li><li>スマホのカメラで QR を読み、パスキーを作ります。</li><li>スマホに出た 4 桁の番号を PC に入れて承認します。</li></ol>{}
<h3>すべての端末をなくしたとき</h3><p>「アカウントを復旧する」へ進み、保存しておいたリカバリー QR を読み込みます。24 時間後に復旧が完了します。</p>
<p class="note">QR は他の人に見せたり、写真を送ったりしないでください。</p></details>)", phone);
}

Html login(const Request& request, std::string_view mode) {
	const bool returning = has_used_passkey(request);
	return html(R"(<main class="center" inert><section class="login" data-login-page="{}">{}<h1>Cernere</h1>
<div data-service-device hidden><button class="wide" type="button" data-login="registered" hidden>登録端末でログイン</button>
<label class="check"><input type="checkbox" data-remember>パスキーでログインしてこの端末を登録する</label></div>
<div data-returning {}><button class="primary wide" type="button" data-login="passkey">パスキーでログイン</button></div>
<div data-first {}><button class="primary wide" type="button" data-start>はじめて使う</button><p class="note">新規アカウントで登録します</p>
<button class="wide" type="button" data-login="phone">スマホでログイン</button></div>
<p class="note" role="status" data-status></p><p class="right"><a href="/recover" data-recover>アカウントを復旧する</a></p></section></main>)",
	            mode, help(!returning), hidden(!returning), hidden(returning));
}
Html own_login(const Request& request) { return login(request, "self"); }
Html service_login(const Request& request) { return login(request, "service"); }

Html callback(const Request&) { return html(R"(<main class="center" inert><p class="note" role="status" data-status>ログインを完了しています…</p></main>)"); }

Html start(const Request&) {
	return html(R"(<main class="page narrow" inert><h1>Cernere をはじめる</h1><p class="notice bad" role="alert" data-error hidden></p>
<section class="panel"><p class="note" data-from-vob hidden>Discord で受け取ったリンクで登録します。V.O.B のメンバーとして作られます。</p>
<p class="note" data-needs-approval>作ったあと、管理者が許可すると、ほかのサービスを使えるようになります。</p>
<form data-signup><label for="name">名前</label><input id="name" name="name" maxlength="80" required autocomplete="nickname">
<p class="note">Cernere とつながるサービスに表示される名前です。あとから変えられます。「はじめる」を押すと、この端末にパスキーを作ります。作り終えたときにアカウントができます。</p>
<button class="primary">はじめる</button></form>
<section data-first-admin hidden aria-live="polite"><h2>最初の管理者を登録する</h2>
<p>この端末で本人が作成したパスキーに限り、管理端末で次の照合番号を承認してください。ほかの人の番号は使わないでください。</p>
<p><code data-registration-digest></code></p>
<p class="note">まだ登録は完了していません。この番号の表示から2分以内に承認し、次へ進んでください。</p>
<button type="button" class="primary" data-continue-owner>承認した登録を完了する</button></section>
</section><p><a href="/login" data-back>パスキーを持っている (ログインに戻る)</a></p></main>)");
}

Html recover(const Request&) {
	return html(R"(<main class="page narrow" inert><h1>アカウントを復旧する</h1><p class="notice bad" role="alert" data-error hidden></p>
<section class="panel" data-choices><p><a class="button primary" href="/recover/qr" data-to-qr>リカバリー QR で復旧する</a></p>
<h2>QR が無いとき</h2><p class="note">利用しているサービスの管理者に、アカウントを復旧したいことを伝えてください。本人確認のあとに届く復旧リンクを開くと、新しいパスキーを登録できます。</p></section>
<section class="panel" data-operator hidden><p class="note">管理者が本人確認のあとに発行した、回復用のリンクを使います。登録が終わると、管理者が指定した古いパスキーと、以前のログインは使えなくなります。</p>
<button class="primary" type="button" data-use-link>新しいパスキーを登録する</button></section>
<section class="panel" data-done hidden><p>新しいパスキーを登録し、以前のセッションを失効しました。新しいパスキーでログインしてください。</p><a class="button primary" href="/login">ログインへ</a></section>
<p><a href="/login" data-back>ログインに戻る</a></p></main>)");
}

Html recover_with_qr(const Request&) {
	return html(R"(<main class="page narrow" inert><h1>リカバリー QR で戻す</h1><p class="notice bad" role="alert" data-error hidden></p>
<section class="panel" data-read><h2>1. QR を読み込む</h2>
<p class="note">登録のときに保存したリカバリー QR を読み込み、この端末に新しいパスキーを作ります。作ってから <strong>24 時間後</strong> に回復が完了します。その間に、なくしたはずの端末から取り消されると回復しません。</p>
<button type="button" data-scan hidden>カメラで読み取る</button><video muted playsinline hidden></video>
<label for="picture">画像ファイルから読み込む</label><input id="picture" type="file" accept="image/*">
<form data-recover-code><label for="code">手入力 (画像の下に印字された文字列)</label><input id="code" name="code" class="code" autocomplete="off" spellcheck="false" required>
<button class="primary">新しいパスキーを作る</button></form></section>
<section class="panel" data-waiting hidden><h2>2. 24 時間待つ</h2><p>回復の手続きを始めました。<strong data-eligible></strong> 以降に、このページを開き直して「回復を完了する」を押してください。それまでは今までのパスキーも使えます。</p></section>
<section class="panel"><h2>回復を完了する</h2><p class="note">24 時間が過ぎたら、この端末に作った新しいパスキーで完了します。完了すると、古いパスキーとすべての端末のログインは使えなくなります。</p>
<button type="button" data-confirm-recovery>回復を完了する</button></section></main>)");
}

Html add_device(const Request&) {
	return html(R"(<main class="page narrow" inert><h1>この端末を追加する</h1><p class="notice bad" role="alert" data-error hidden></p>
<section class="panel" data-ask hidden><p><strong data-account></strong> のアカウントに、この端末のパスキーを追加します。</p>
<p class="note">自分のアカウントでなければ、追加しないでください。他人から「ログインのためにこの QR を読んで」と頼まれた場合は、相手のアカウントに入ってしまいます。</p>
<div class="actions"><button type="button" data-decline>やめる</button><button class="primary" type="button" data-accept>パスキーを作って追加する</button></div></section>
<section class="panel" data-match hidden><p>元の端末で、次の番号を入力して承認してください。</p><p class="match" data-code></p>
<p class="note">承認されたら、この端末のパスキーでログインできます。番号を他人に伝えないでください。</p><a class="button primary" href="/login">ログインへ</a></section>
<p class="note" role="status" data-status>確認しています…</p></main>)");
}

constexpr auto doors = std::to_array<Door>({
    {"/login", "ログイン", "login", own_login},
    {"/composite/login", "ログイン", "login", service_login},
    {"/composite/callback", "ログイン", "callback", callback},
    {"/start", "はじめる", "start", start},
    {"/recover", "アカウントの復旧", "recover", recover},
    {"/recover/qr", "アカウントの復旧", "recover", recover_with_qr},
    {"/device-register", "端末の追加", "add-device", add_device},
});

} // namespace

const Door* door_at(std::string_view path) {
	const auto found = std::ranges::find(doors, path, &Door::path);
	return found == doors.end() ? nullptr : &*found;
}

} // namespace cr::app::screens

// Domain: web-frontend
// @spec サービスの自動接続 / 2. 画面
// /connect: 管理者が Concordia を開いてログインしたときに来る。つながっていれば、何も出さずに戻る。
#include "app/auth_code.hpp"
#include "app/screen_desk.hpp"
#include "app/service_connect.hpp"

namespace cr::app::screens {

namespace {

/** サービスが付けてきた値。形が違えば、どこへも戻さずに断る。 */
struct Arrival {
	const connect::Kind& kind;
	std::string host, state, challenge, client_id;

	[[nodiscard]] Json payload() const {
		return Json{{"service", std::string(kind.name)}, {"host", host}, {"codeChallenge", challenge}, {"clientId", client_id}};
	}
	[[nodiscard]] Json back(const std::string& answer) const { return Json{{"go", connect::return_url(host, answer + "&state=" + state)}}; }
};

Arrival arrival(const Desk& desk) {
	const auto* kind = connect::find_kind(desk.at("service"));
	const auto host = desk.at("host"), state = desk.at("state");
	constexpr std::string_view base64url = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
	if (kind == nullptr || state.size() < 32 || state.size() > 128 || state.find_first_not_of(base64url) != std::string::npos ||
	    !is_pkce_s256_challenge(std::string_view(desk.at("code_challenge")))) {
		throw AppError(400, "このアドレスは途中で切れているか、古くなっています。サービスをもう一度開いてください。");
	}
	if (!connect::is_connectable(desk.services.auth.config, host)) throw AppError(400, "この名前のサービスは、自動ではつなげません。Cernere と同じドメインの下の名前だけをつなげます。");
	return {*kind, host, state, desk.at("code_challenge"), desk.at("client_id")};
}

void act(Desk& desk, const std::string& operation) {
	const auto from = arrival(desk);
	if (operation == "deny") {
		desk.result = from.back("error=denied");
		return;
	}
	const bool known = operation == "approve" || operation == "link" || operation == "relink";
	if (!known) unknown_operation();
	const Json given = desk.ask("service_connect", operation == "approve" ? "login" : operation, from.payload());
	// 番号の使い道は番号の側に書いてある。first は、サービスがどちらの口へ出すかを選ぶための印。
	desk.result = from.back((operation == "approve" ? "code=" : "first=1&code=") + text(given, "code"));
}

Html show(Desk& desk) {
	const auto from = arrival(desk);
	const Json now = desk.ask("service_connect", "describe", from.payload());
	const auto title = from.kind.title;
	// つながっていれば、確かめを出さずにログインへ進む。
	if (truth(now, "linked")) {
		return desk.sent("do") ? html(R"(<form data-form><p class="note">{} に入れませんでした。</p><div class="actions"><button class="primary" name="do" value="approve">もう一度試す</button></div></form>)", title)
		                       : html(R"(<p class="note" role="status">{} に入っています…</p><form data-form data-now hidden><button name="do" value="approve">続ける</button></form>)", title);
	}
	if (truth(now, "registered")) {
		return html(R"(<section class="panel"><p class="lead"><strong>{}</strong> の <strong>{}</strong> は、前に一度つないであります。</p>
<p>入れ直したり、保存した鍵をなくしたりしたときだけ、つなぎ直してください。前の鍵は使えなくなります。覚えがなければ、やめてください。</p>
<form data-form><div class="actions"><button name="do" value="deny">やめる</button><button class="primary" name="do" value="relink">パスキーで確かめて、つなぎ直す</button></div></form></section>)",
		            title, from.host);
	}
	return html(R"(<section class="panel"><p class="lead"><strong>{}</strong> の <strong>{}</strong> を、この Cernere につなぎます。</p>
<p>押すのは最初の 1 回だけです。登録と鍵の受け渡しは自動で済み、次からはログインだけで入れます。</p>
<p class="note">今開こうとしていたアドレスと同じか、名前を確かめてください。</p>
<form data-form><div class="actions"><button name="do" value="deny">やめる</button><button class="primary" name="do" value="link">つなぐ</button></div></form></section>)",
	            title, from.host);
}

} // namespace

const Page connect_page{"/connect", "サービスをつなぐ", Page::For::admin, false, true, false, show, act};

} // namespace cr::app::screens

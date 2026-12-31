// Domain: web-frontend
// @spec 画面の配信 / 4. 画面の一覧
// ほかのサービスへ入る前の確認: サービスの権限 (/consent) と、OIDC の許可 (/oidc/consent)。
#include "app/screen_desk.hpp"

namespace cr::app::screens {

namespace {

// ── /consent?ticket=… ──

/** 入力の誤りは errors に入れて 422。ログインが要るなら LoginNeeded。 */
Json ask_ticket(Desk& desk, const std::string& path, const Json& body) {
	const auto reply = desk.api(path, body);
	if (reply.status == 200) return reply.body;
	if (text(reply.body, "code") == "consent_session_required" && desk.visitor() == nullptr) throw LoginNeeded{};
	if (reply.body.contains("fieldErrors")) {
		desk.errors = reply.body.at("fieldErrors");
		throw AppError(422, "入力内容を確認してください。");
	}
	throw AppError(reply.status, text(reply.body, "error"), text(reply.body, "code"));
}

void decide(Desk& desk, const std::string& operation) {
	const auto ticket = desk.at("ticket");
	if (operation != "grant" && operation != "deny") unknown_operation();
	Json body{{"ticket", ticket}, {"decision", operation}, {"recommended", desk.fields("recommended")}};
	if (operation == "grant") {
		const Json declared = ask_ticket(desk, "consent/ticket", Json{{"ticket", ticket}}).value("signupFields", Json());
		if (declared.is_object()) body["fields"] = signup_values(desk, declared);
	}
	desk.result = Json{{"outcome", ask_ticket(desk, "consent/decide", body)},
	                   {"message", operation == "grant" ? "許可しました。サービスの画面に戻り、もう一度ログインしてください。" : "許可しなかったため、このサービスにはログインしませんでした。"}};
}

Html show_consent(Desk& desk) {
	const auto ticket = desk.at("ticket");
	if (ticket.empty()) throw AppError(400, "確認する要求が指定されていません。サービスからもう一度ログインしてください。");
	const Json asked = ask_ticket(desk, "consent/ticket", Json{{"ticket", ticket}});
	const Json view = asked.at("view");
	const auto service = text(asked, "serviceName");
	const auto chosen = desk.fields("recommended");
	return html(R"(<p class="note"><strong>{}</strong> を使うために、次の権限を確認してください。{}</p><form data-form>{}{}
<p class="note">あとから Cernere の「サービスの権限」で、推奨の取り消しや利用の停止ができます。</p>
<div class="actions"><button name="do" value="deny" formnovalidate>許可しない</button><button class="primary" name="do" value="grant">許可して続ける</button></div></form>)",
	            service, truth(view, "reconsent") ? "前回の確認から権限が増えています。" : "", permissions(view, desk.sent("do") ? &chosen : nullptr),
	            signup_inputs(desk, service, asked.value("signupFields", Json())));
}

// ── /oidc/consent?request_id=… ──

std::string scope_label(const std::string& scope) {
	if (scope == "openid") return "基本的な ID (あなたを識別する固有 ID)";
	if (scope == "email") return "メールアドレス";
	if (scope == "profile") return "プロフィール (表示名・ユーザー名・アイコン)";
	return scope;
}

void decide_oidc(Desk& desk, const std::string& operation) {
	Json body{{"request_id", desk.at("request_id")}};
	if (operation == "approve") {
		if (desk.sent("chosen")) body["recommended"] = desk.fields("recommended");
		if (desk.sent("mcp")) body["mcp_permissions"] = desk.fields("mcp_permission");
	} else if (operation != "deny") {
		unknown_operation();
	}
	desk.result = Json{{"go", desk.oidc("POST", operation, "", body).at("redirectTo")}};
}

Html show_oidc(Desk& desk) {
	const auto id = desk.at("request_id");
	if (id.empty()) throw AppError(400, "認可の要求が指定されていません。");
	const Visitor& me = desk.member();
	const Json asked = desk.oidc("GET", "request", "request_id=" + lapilli::url::encode_uri_component(id));
	const bool again = truth(asked, "reauthenticationRequired");
	const Json consent = asked.value("consent", Json()), mcp = asked.value("mcp", Json());
	Html details;
	if (mcp.is_object()) {
		Html choices;
		for (const auto& permission : mcp.at("permissions")) {
			choices += html(R"(<label class="check"><input type="checkbox" name="mcp_permission" value="{}">{}</label>)", permission.get<std::string>(), permission.get<std::string>());
		}
		details = html(R"(<input type="hidden" name="mcp" value="1"><fieldset data-choose-one><legend>サービスの操作権限</legend><p><strong>{}</strong></p><p class="note">{}</p>{}</fieldset>)",
		               text(mcp, "projectKey"), text(mcp, "resource"), choices);
	} else if (consent.is_object()) {
		details = html(R"(<input type="hidden" name="chosen" value="1">{})", permissions(consent.at("view")));
	} else {
		Html scopes;
		for (const auto& scope : asked.value("scopes", Json::array())) scopes += html(R"(<li>{}</li>)", scope_label(scope.get<std::string>()));
		details = html(R"(<p class="lead">共有される情報</p><ul>{}</ul>)", scopes);
	}
	const auto message = text(asked, "authenticationMessage");
	const Html login = again ? html(R"(<div class="notice" role="status"><p>{}</p><button type="button" data-sign-in-again>もう一度ログインする</button></div>)",
	                                message.empty() ? std::string("もう一度ログインが必要です。") : message)
	                         : Html();
	const auto target = lapilli::url::parse(text(asked, "redirectUri"));
	// 前に許した内容で足りていれば、確認を出さずに進む。
	const Html proceed = truth(consent, "satisfied") && !again && !desk.sent("do") ? html(R"(<form data-form data-now><button name="do" value="approve">続ける</button></form>)") : Html();
	return html(R"(<p class="note"><strong>{}</strong> が、あなたの Cernere アカウントへのアクセスを求めています。</p>{}<p class="note">ログイン中: <strong>{}</strong></p>{}
<form data-form>{}<p class="note">許可すると <strong>{}</strong> に移ります。</p>
<div class="actions"><button name="do" value="deny" formnovalidate>拒否</button><button class="primary" name="do" value="approve" {}>許可する</button></div></form>)",
	            text(asked, "clientName"), login, me.name, proceed, details, target ? target->host() : text(asked, "redirectUri"), portus::markup::disabled(again));
}

} // namespace

const Page consent_page{"/consent", "サービスの権限の確認", Page::For::anyone, true, true, true, show_consent, decide};
const Page oidc_consent_page{"/oidc/consent", "アクセスの許可", Page::For::member, true, true, true, show_oidc, decide_oidc};

} // namespace cr::app::screens

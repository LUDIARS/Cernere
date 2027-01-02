// Domain: web-frontend
// @spec 画面の配信 / 3. 画面の中身
#include "app/screen_desk.hpp"

#include <algorithm>
#include <utility>

#include "app/action_policy.hpp"
#include "app/oidc_http.hpp"
#include "app/passkey.hpp"
#include "app/user_session.hpp"
#include "core/jwt.hpp"
#include "core/time.hpp"

namespace cr::app::screens {

Desk::Desk(Services used, const front::Request& request, AuthRequestCtx context)
    : services(used), context_(std::move(context)), form_(lapilli::url::parse_query(request.body)),
      address_(lapilli::url::parse_query(request.query)), authorization_(front::header_or_empty(request, "authorization")) {
	const auto token = core::jwt::extract_bearer(authorization_);
	if (!token) return;
	Json claims;
	try {
		claims = verify_user_token(services.auth.db, services.auth.config, *token, core::now_ms() / 1000);
	} catch (const Revoked&) {
		return;
	}
	Visitor found;
	found.id = claims.at("sub").get<std::string>();
	found.binding = http_action_binding(*token);
	if (claims.contains("deviceId") && claims.at("deviceId").is_string()) found.device_id = claims.at("deviceId").get<std::string>();
	const auto state = current_user_state(services.auth.db, found.id);
	found.admin = state.role == "admin";
	found.approved = state.effective_access_status == "active";
	const auto rows = services.auth.db.query("SELECT display_name FROM users WHERE id = $1", {found.id});
	if (!rows.empty()) found.name = rows.rows[0][0].value_or("");
	found.verified_claims = std::move(claims);
	visitor_ = std::move(found);
}

const Visitor& Desk::member() const {
	if (!visitor_) throw LoginNeeded{};
	return *visitor_;
}

Json Desk::ask(const std::string& module, const std::string& action, const Json& payload) {
	const Visitor& person = member();
	if (const auto target = ws_proof_target(person.id, module, action, payload)) prove(target->action, target->resource);
	return services.dispatcher.call({person.id, person.binding, module, action, payload, &person.verified_claims}, context_.action_proof);
}

void Desk::prove(const std::string& action, const std::string& resource) const {
	if (context_.action_proof.empty()) throw ProofNeeded{action, resource};
}

HttpReply Desk::api(const std::string& path, const Json& body) {
	return run_auth_route(services.auth, path, path == "consent/ticket" ? text(body, "ticket") : body.dump(), authorization_, context_);
}

Json Desk::oidc(const std::string& method, const std::string& path, const std::string& query, const Json& body) {
	front::Request inner;
	inner.method = method;
	inner.path = "/api/auth/oidc/" + path;
	inner.query = query;
	inner.target = inner.path;
	inner.body = method == "GET" ? std::string() : body.dump();
	if (!authorization_.empty()) inner.headers.emplace_back("authorization", authorization_);
	oidc::Provider provider{services.auth.db, services.redis, services.auth.config, services.oidc_keys};
	const auto reply = front::handle_oidc(provider, services.auth.sessions, inner);
	const Json answer = lapilli::json::try_parse(reply.body).value_or(Json::object());
	if (reply.status != 200) throw AppError(reply.status, text(answer, "error"), text(answer, "code"));
	return answer;
}

std::string Desk::field(std::string_view name) const {
	if (const auto value = lapilli::url::query_get(form_, name)) return *value;
	return at(name);
}
bool Desk::sent(std::string_view name) const { return lapilli::url::query_get(form_, name).has_value(); }
std::vector<std::string> Desk::fields(std::string_view name) const { return lapilli::url::query_get_all(form_, name); }
std::string Desk::at(std::string_view name) const { return lapilli::url::query_get(address_, name).value_or(""); }

void unknown_operation() { throw AppError(400, "Unknown screen operation"); }

std::string text(const Json& value, const char* key) {
	if (!value.is_object()) return {};
	const auto found = value.find(key);
	return found != value.end() && found->is_string() ? found->get<std::string>() : std::string();
}
bool truth(const Json& value, const char* key) { return value.is_object() && value.contains(key) && value.at(key) == true; }

Html when(const std::string& iso) { return iso.empty() ? Html() : html(R"(<time datetime="{}">{}</time>)", iso, iso); }

namespace {

using Words = std::initializer_list<std::pair<std::string_view, std::string_view>>;

std::string word(Words words, std::string_view name) {
	const auto found = std::ranges::find(words, name, [](const auto& entry) { return entry.first; });
	return std::string(found == words.end() ? name : found->second);
}

std::string permission_label(const std::string& key) {
	if (key == "identity.basic") return "基本的な ID (あなたを識別する固有 ID)";
	const auto dot = key.find('.');
	if (dot == std::string::npos) return key;
	const auto kind = key.substr(0, dot);
	const auto name = key.substr(dot + 1);
	if (kind == "profile") {
		return "プロフィール: " + word({{"login", "ユーザー名"}, {"displayName", "表示名"}, {"email", "メールアドレス"}, {"avatarUrl", "アイコン"}, {"role", "Cernere のロール"},
		                                {"bio", "自己紹介"}, {"roleTitle", "役割"}, {"expertise", "得意分野"}, {"hobbies", "趣味"}},
		                               name);
	}
	if (kind == "identity_claim") return word({{"discord_id", "Discord の ID"}, {"discord_username", "Discord のユーザー名"}}, name);
	if (kind == "user_data") return "サービスに預けるデータ: " + (name.starts_with("module:") ? name.substr(7) : name);
	if (kind == "oidc") return word({{"email", "メールアドレス"}, {"profile", "プロフィール (表示名・ユーザー名・アイコン)"}}, name);
	return key;
}

std::string joined(const Json& names, const char* separator) {
	std::string out;
	if (!names.is_array()) return out;
	for (const auto& name : names) {
		if (name.is_string()) out += (out.empty() ? "" : separator) + name.get<std::string>();
	}
	return out;
}

std::string audience_label(const std::string& audience, const Json& services) {
	if (audience == "other_services") return "他のサービス: " + joined(services, "、");
	return word({{"self", "あなただけ"}, {"service_users", "このサービスの他の利用者"}, {"public", "誰でも (ログインしていない人を含む)"}}, audience);
}

std::string readers(const Json& permission) {
	const Json visible = permission.value("visibleTo", Json::array());
	if (visible.empty()) return text(permission, "key") == "identity.basic" ? "このサービス" : "サービスが申告していません";
	std::string out;
	for (const auto& entry : visible) {
		out += (out.empty() ? "" : " / ") + audience_label(text(entry, "audience"), entry.value("services", Json())) +
		       (text(entry, "source") == "cernere" ? " (Cernere が共有)" : " (サービスの申告)");
	}
	return out;
}

Html permission_row(const Json& permission, bool required, bool on) {
	const auto key = text(permission, "key");
	const auto label = permission_label(key);
	const auto purpose = text(permission, "purpose");
	const Html box = required ? html(R"(<input type="checkbox" checked disabled aria-label="{}">)", label)
	                          : html(R"(<input type="checkbox" name="recommended" value="{}" aria-label="{}" {}>)", key, label, portus::markup::checked(on));
	return html(R"(<li>{}<div><strong>{}</strong>{}{}
<p class="note">目的: {}</p><p class="note">誰が読めるか: {}</p>{}</div></li>)",
	            box, label, truth(permission, "sharedBeyondSelf") ? html(R"( <span class="badge red" title="あなた以外も読めます">他の人も読める</span>)") : Html(),
	            truth(permission, "isNew") ? html(R"( <span class="badge blue">新規</span>)") : Html(),
	            purpose.empty() ? std::string("サービスが目的を申告していません") : purpose, readers(permission),
	            truth(permission, "privacyDependent") ? html(R"(<p class="note">プロフィールの公開設定が「公開」のときだけ、サービスに渡ります。</p>)") : Html());
}

} // namespace

Html permissions(const Json& view, const std::vector<std::string>* chosen) {
	Html required, recommended;
	for (const auto& permission : view.value("required", Json::array())) required += permission_row(permission, true, true);
	for (const auto& permission : view.value("recommended", Json::array())) {
		// 既定は外しておく。前に許したものか、今選んでいるものだけ入れる。
		const bool on = chosen ? std::ranges::contains(*chosen, text(permission, "key")) : text(permission, "decision") == "granted";
		recommended += permission_row(permission, false, on);
	}
	Html out = html(R"(<p class="lead">必須 (許可しないと利用できません)</p><ul class="permissions">{}</ul>)", required);
	if (!recommended.empty()) out += html(R"(<p class="lead">推奨 (外しても利用できます)</p><ul class="permissions">{}</ul>)", recommended);
	if (!truth(view, "declared")) {
		out += html(R"(<p class="note">このサービスは権限の目的を申告していません。管理者が許可した範囲を推奨として表示しています。</p>)");
	}
	return out;
}

namespace {

std::string input_name(const Json& field) { return "field." + text(field, "column"); }

/** 送られた値か、保存してある値を、フォームの文字で。 */
std::string input_value(const Desk& desk, const Json& field) {
	if (desk.sent(input_name(field))) return desk.field(input_name(field));
	const Json value = field.value("value", Json());
	if (value.is_boolean()) return value.get<bool>() ? "true" : "false";
	if (value.is_string()) return value.get<std::string>();
	return value.is_null() ? std::string() : value.dump();
}

Html options(const Json& choices, const std::string& value) {
	Html out = html(R"(<option value="">選んでください</option>)");
	for (const auto& choice : choices) out += html(R"(<option value="{}" {}>{}</option>)", text(choice, "value"), portus::markup::selected(text(choice, "value") == value), text(choice, "label"));
	return out;
}

std::string number_or_empty(const Json& field, const char* key) {
	return field.contains(key) && field.at(key).is_number() ? field.at(key).dump() : std::string();
}

Html signup_input(const Json& field, const std::string& value) {
	const auto kind = text(field, "input"), name = input_name(field), hint = text(field, "placeholder"), longest = number_or_empty(field, "maxLength");
	const Json choices = field.value("options", Json()).is_array() ? field.at("options") : Json::array();
	if (kind == "tabs") {
		Html out;
		for (const auto& choice : choices) {
			out += html(R"(<label class="tab"><input type="radio" name="{}" value="{}" {}>{}</label>)", name, text(choice, "value"),
			            portus::markup::checked(text(choice, "value") == value), text(choice, "label"));
		}
		return html(R"(<div class="tabs" role="radiogroup" aria-label="{}">{}</div>)", text(field, "label"), out);
	}
	if (kind == "select") return html(R"(<select id="{}" name="{}">{}</select>)", name, name, options(choices, value));
	if (kind == "boolean") {
		return html(R"(<select id="{}" name="{}">{}</select>)", name, name,
		            options(Json::array({Json{{"value", "true"}, {"label", "はい"}}, Json{{"value", "false"}, {"label", "いいえ"}}}), value));
	}
	if (kind == "number") {
		return html(R"(<input id="{}" name="{}" type="number" inputmode="numeric" step="1" min="{}" placeholder="{}" value="{}">)", name, name,
		            number_or_empty(field, "minimum"), hint, value);
	}
	// maxlength="" は上限なしになる。
	if (kind == "textarea") return html("<textarea id=\"{}\" name=\"{}\" rows=\"3\" maxlength=\"{}\" placeholder=\"{}\">\n{}</textarea>", name, name, longest, hint, value);
	return html(R"(<input id="{}" name="{}" type="text" maxlength="{}" placeholder="{}" value="{}">)", name, name, longest, hint, value);
}

std::string field_readers(const Json& field) {
	if (const Json shared = field.value("sharedWith", Json()); shared.is_array()) {
		return shared.empty() ? "このサービス" : "このサービス / " + audience_label("other_services", shared);
	}
	std::string out;
	if (const Json visible = field.value("visibleTo", Json()); visible.is_array()) {
		for (const auto& audience : visible) out += (out.empty() ? "" : " / ") + audience_label(audience.get<std::string>(), Json());
	}
	return out.empty() ? "このサービス" : out;
}

} // namespace

Html signup_inputs(Desk& desk, const std::string& service, const Json& declared) {
	if (!declared.is_object() || declared.value("fields", Json::array()).empty()) return {};
	Html rows;
	for (const auto& field : declared.at("fields")) {
		const auto name = input_name(field);
		const auto error = text(desk.errors, text(field, "column").c_str());
		const Json shown_when = field.value("visibleWhen", Json());
		const auto condition = shown_when.is_object() ? "field." + text(shown_when, "column") : std::string();
		rows += html(R"(<div class="field" data-when="{}" data-is="{}"><label for="{}">{}{}</label>{}{}{}<p class="note">誰が読めるか: {}</p></div>)", condition,
		             text(shown_when, "value"), name, text(field, "label"),
		             truth(field, "required") ? html(R"(<span class="red" aria-label="必須"> *</span>)") : html("（任意）"), signup_input(field, input_value(desk, field)),
		             error.empty() ? Html() : html(R"(<p class="red" role="alert">{}</p>)", error),
		             text(field, "help").empty() ? Html() : html(R"(<p class="note">{}</p>)", text(field, "help")), field_readers(field));
	}
	return html(R"(<p class="lead">{} で使う情報</p>{}<p class="note"><span class="red">*</span> は必須です。</p>)", service, rows);
}

Json signup_values(const Desk& desk, const Json& declared) {
	Json out = Json::object();
	for (const auto& field : declared.value("fields", Json::array())) {
		const auto kind = text(field, "input"), value = desk.field(input_name(field));
		const bool absent = value.empty() && kind != "text" && kind != "textarea";
		out[text(field, "column")] = absent ? Json(nullptr) : kind == "boolean" ? Json(value == "true") : Json(value);
	}
	return out;
}

} // namespace cr::app::screens

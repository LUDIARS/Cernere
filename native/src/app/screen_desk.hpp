// Domain: web-frontend
// @spec 画面の配信 / 3. 画面の中身
#pragma once
// 画面の中身を組み立てるときに使うもの。1 回の要求に 1 つ作る。
//
// 画面は DB を直接読まない。/auth の操作 (Dispatcher) と HTTP の認証 API を、同じプロセスの中で呼ぶ。
// 許可待ち・回数の上限・権限・操作の証明・監査は、どれも API と同じ所で確かめられる。

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/auth_http.hpp"
#include "app/dispatch.hpp"
#include "app/http_reply.hpp"
#include "app/oidc.hpp"
#include "lapilli/url.hpp"
#include "portus/markup.hpp"

namespace cr::app::screens {

using portus::markup::Flag;
using portus::markup::Html;
using portus::markup::html;
using portus::markup::Link;

/** 本人確認が要る操作。ブラウザがパスキーで証明を取り、同じ要求をもう一度送る。 */
struct ProofNeeded {
	std::string action, resource;
};
/** Cernere へのログインが要る。 */
struct LoginNeeded {};

struct Visitor {
	std::string id, name;
	std::string binding; // 操作の証明と監査が使う、token の見分け
	std::optional<std::string> device_id;
	bool admin = false;
	bool approved = false;
	Json verified_claims = nullptr;
};

class Desk {
public:
	struct Services {
		AuthDeps auth;
		Dispatcher& dispatcher;
		SessionRegistry& registry;
		const OidcKeys& oidc_keys;
		io::Redis& redis;
		/** Concordia の本人認可の結果を受け取る、同じ機械のアドレス。使わなければ空。 */
		std::string owner_receiver;
	};
	Desk(Services services, const front::Request& request, AuthRequestCtx context);

	/** ログインしている人。まだなら nullptr。 */
	[[nodiscard]] const Visitor* visitor() const { return visitor_ ? &*visitor_ : nullptr; }
	/** ログインが要る画面で使う。まだなら LoginNeeded。 */
	[[nodiscard]] const Visitor& member() const;
	/** 名前を変えたので、この応答のメニューから新しい名前で出す。 */
	void rename(std::string name) { visitor_->name = std::move(name); }

	/** /auth の操作を、本人として呼ぶ。失敗は AppError など。証明が要れば ProofNeeded。 */
	Json ask(const std::string& module, const std::string& action, const Json& payload = Json::object());
	/** 証明がまだ付いていなければ ProofNeeded (ask の外で、証明の要る API を呼ぶ前に)。 */
	void prove(const std::string& action, const std::string& resource) const;
	/** HTTP の認証 API を呼ぶ (パスキーと同意)。path は /api/auth/ の後ろか、経路の名前。 */
	HttpReply api(const std::string& path, const Json& body = Json::object());
	/** OIDC の同意の API。 */
	Json oidc(const std::string& method, const std::string& path, const std::string& query, const Json& body = Json::object());

	/** 送られたフォームの値。無ければ、開いているアドレスの値。どちらも無ければ空。 */
	[[nodiscard]] std::string field(std::string_view name) const;
	[[nodiscard]] bool sent(std::string_view name) const;
	[[nodiscard]] std::vector<std::string> fields(std::string_view name) const;
	/** 開いているアドレスの値。 */
	[[nodiscard]] std::string at(std::string_view name) const;

	/** 操作が済んだことを、画面の上に出す。 */
	void say(std::string text) { said = std::move(text); }
	std::string said;
	/** 操作の結果として、画面の上に 1 回だけ見せるもの (発行した鍵)。 */
	Html made;
	/** 画面の代わりにブラウザへ渡す結果 ({"outcome": …} か {"go": …})。 */
	std::optional<Json> result;
	/** 入力の誤り (列名 → 文言)。 */
	Json errors = Json::object();

	Services services;

private:
	AuthRequestCtx context_;
	lapilli::url::QueryList form_, address_;
	std::string authorization_;
	std::optional<Visitor> visitor_;
};

struct Page {
	/** ブラウザが開くアドレス。 */
	std::string_view path;
	std::string_view title;
	enum class For { anyone, member, admin } audience = For::member;
	/** 許可待ちの人にも開く。 */
	bool while_waiting = false;
	/** メニューを付けない。ほかの画面 (サービスか、本人の管理画面) から開かれて、用が済めばそこへ戻る。 */
	bool alone = false;
	/** ほかのサービスの画面の中に出してよい。 */
	bool embeddable = false;
	Html (*show)(Desk&) = nullptr;
	/** フォームの操作 (do の値) を実行する。知らない操作は AppError(400)。 */
	void (*act)(Desk&, const std::string& operation) = nullptr;
};

[[noreturn]] void unknown_operation();

// ── どの画面でも使う部品 ──
std::string text(const Json& value, const char* key);
bool truth(const Json& value, const char* key);
/** 日時。ブラウザがその人の時刻に直す。 */
Html when(const std::string& iso);
/** 権限の一覧 (/consent・/oidc/consent・サービスの権限)。推奨は name="recommended"。 */
Html permissions(const Json& view, const std::vector<std::string>* chosen = nullptr);
/** 「<サービス名> で使う情報」の入力欄 (signup_fields)。宣言が無ければ空。 */
Html signup_inputs(Desk& desk, const std::string& service, const Json& declared);
/** signup_inputs の欄から送られた値。 */
Json signup_values(const Desk& desk, const Json& declared);
/** 組織の画面に足す「GLab の在籍」。その組織でないか、扱えない人なら空。 */
Html glab_members(Desk& desk, const std::string& organization);
/** 「GLab の在籍」の操作。別の操作なら false。 */
bool act_on_glab(Desk& desk, const std::string& operation);

extern const Page own_data_page, own_profile_page, permissions_page, devices_page, logins_page, access_page, onboarding_page, organizations_page, services_page,
    review_page, consent_page, oidc_consent_page, concordia_page, connect_page;

} // namespace cr::app::screens

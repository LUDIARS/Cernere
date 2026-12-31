// Domain: native-live-verification
#pragma once
// 窓を出さないブラウザ (Chromium・Chrome) を起動し、画面を人の手順のとおりに動かす。パスキーは、ブラウザの仮想の認証器で作る。
// CR_BROWSER でブラウザを指す。無ければ、いつもの置き場所を探す。

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "lapilli/crypto.hpp"
#include "lapilli/json.hpp"
#include "portus/id.hpp"
#include "portus/ws.hpp"

namespace cr::test {

using BrowserJson = lapilli::json::Json;

inline std::string browser_path() {
	if (const char* named = std::getenv("CR_BROWSER"); named != nullptr && *named != '\0') return named;
	for (const char* path : {"/usr/bin/google-chrome", "/usr/bin/chromium", "/usr/bin/chromium-browser"}) {
		if (std::filesystem::exists(path)) return path;
	}
	return {};
}

/** ブラウザ 1 つと、その操作の接続 (CDP)。命令は 1 つずつ送って答えを待つ。 */
class Browser {
public:
	Browser() : home_(std::filesystem::temp_directory_path() / ("cernere-browser-" + portus::uuidv4())) {
		std::filesystem::create_directories(home_);
		std::vector<std::string> arguments{browser_path(), "--headless=new", "--remote-debugging-port=0", "--user-data-dir=" + home_.string(), "--no-first-run", "--disable-gpu",
		                                   "--disable-background-networking", "--disable-component-update", "--disable-sync", "--no-proxy-server", "--disable-dev-shm-usage",
		                                   "--disable-popup-blocking", "--lang=ja"};
		// コンテナの中は root なので、ブラウザの sandbox は使えない。
		if (geteuid() == 0) arguments.emplace_back("--no-sandbox");
		arguments.emplace_back("about:blank");
		const auto log = (home_ / "browser.log").string();
		process_ = fork();
		if (process_ == 0) {
			if (std::freopen(log.c_str(), "w", stderr) == nullptr || std::freopen("/dev/null", "w", stdout) == nullptr) _exit(127);
			std::vector<char*> raw;
			for (auto& argument : arguments) raw.push_back(argument.data());
			raw.push_back(nullptr);
			setenv("HOME", home_.c_str(), 1);
			execv(raw[0], raw.data());
			_exit(127);
		}
		std::string address;
		for (int i = 0; i < 400 && address.empty(); ++i) {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			std::ifstream file(home_ / "DevToolsActivePort");
			std::string port, path;
			if (std::getline(file, port) && std::getline(file, path)) address = "ws://127.0.0.1:" + port + path;
		}
		if (address.empty()) throw std::runtime_error("the browser did not start");
		loop_.loop().dispatch_sync([&] {
			portus::WebSocketClientOptions options;
			options.max_payload = 64 * 1024 * 1024;
			socket_ = portus::connect_websocket(loop_.loop(), address, options);
			socket_->on_open = [this] { signal([this] { open_ = true; }); };
			socket_->on_message = [this](std::string_view data, bool) { receive(BrowserJson::parse(data)); };
			socket_->on_close = [this](int, std::string_view) { signal([this] { closed_ = true; }); };
		});
		std::unique_lock lock(mu_);
		if (!changed_.wait_for(lock, std::chrono::seconds(10), [this] { return open_ || closed_; }) || closed_) throw std::runtime_error("cannot control the browser");
	}
	~Browser() {
		loop_.loop().dispatch_sync([this] {
			socket_->on_message = nullptr;
			socket_->on_close = nullptr;
			socket_->terminate();
		});
		if (process_ > 0) {
			kill(process_, SIGKILL);
			waitpid(process_, nullptr, 0);
		}
		std::error_code ignored;
		std::filesystem::remove_all(home_, ignored);
	}
	Browser(const Browser&) = delete;
	Browser& operator=(const Browser&) = delete;

	/** CDP の命令。断られたら例外。 */
	BrowserJson call(const std::string& method, const BrowserJson& params = BrowserJson::object(), const std::string& session = {}) {
		std::unique_lock lock(mu_);
		const int id = ++last_id_;
		BrowserJson message{{"id", id}, {"method", method}, {"params", params}};
		if (!session.empty()) message["sessionId"] = session;
		socket_->send(message.dump());
		if (!changed_.wait_for(lock, std::chrono::seconds(30), [&] { return answers_.contains(id) || closed_; }) || !answers_.contains(id)) {
			throw std::runtime_error("no answer from the browser: " + method);
		}
		const BrowserJson answer = std::move(answers_.at(id));
		answers_.erase(id);
		if (answer.contains("error")) throw std::runtime_error(method + ": " + answer.at("error").dump());
		return answer.at("result");
	}
	/** 答えを待たずに送る (出来事の中から)。 */
	void tell(const std::string& method, const BrowserJson& params, const std::string& session) {
		int id = 0;
		{
			const std::lock_guard lock(mu_);
			id = -(++last_told_);
		}
		socket_->send(BrowserJson{{"id", 1'000'000 - id}, {"method", method}, {"params", params}, {"sessionId", session}}.dump());
	}

	/** 1 つの窓の出来事 (CDP の event) を受ける。操作の接続のスレッドで、順に呼ばれる。空を渡すと、受けるのをやめる。 */
	using Listener = std::function<void(const std::string& method, const BrowserJson& params)>;
	void listen(const std::string& session, Listener listener) {
		const std::lock_guard lock(listening_);
		if (listener) listeners_[session] = std::move(listener);
		else listeners_.erase(session);
	}

private:
	template <class Change>
	void signal(Change change) {
		{
			const std::lock_guard lock(mu_);
			change();
		}
		changed_.notify_all();
	}
	void receive(BrowserJson message) {
		if (message.contains("id")) {
			const int id = message.at("id").get<int>();
			if (id < 1'000'000) signal([&] { answers_.emplace(id, std::move(message)); });
			return;
		}
		const std::lock_guard lock(listening_);
		if (const auto found = listeners_.find(message.value("sessionId", "")); found != listeners_.end()) found->second(message.at("method").get<std::string>(), message.at("params"));
	}

	std::filesystem::path home_;
	pid_t process_ = -1;
	portus::LoopThread loop_;
	std::shared_ptr<portus::WebSocket> socket_;
	std::mutex mu_;
	std::condition_variable changed_;
	std::map<int, BrowserJson> answers_;
	std::mutex listening_;
	std::map<std::string, Listener> listeners_;
	int last_id_ = 0, last_told_ = 0;
	bool open_ = false, closed_ = false;
};

/** 1 人が使う 1 台の端末。Cookie・保存した値・パスキーは、ほかの端末と混ざらない。 */
class Device {
public:
	/** pages は、テストが用意する画面 (origin で始まるアドレス → HTML)。そこへの要求は、外へ出さずに答える。 */
	Device(Browser& browser, std::map<std::string, std::string> pages) : browser_(browser), pages_(std::move(pages)) {
		context_ = browser_.call("Target.createBrowserContext").at("browserContextId").get<std::string>();
		const auto target = browser_.call("Target.createTarget", {{"url", "about:blank"}, {"browserContextId", context_}}).at("targetId").get<std::string>();
		first_ = attach(target);
		session_ = first_;
	}
	~Device() {
		for (const auto& [session, authenticator] : authenticators_) browser_.listen(session, nullptr);
		try {
			browser_.call("Target.disposeBrowserContext", {{"browserContextId", context_}});
		} catch (const std::exception&) {
			// 片付けだけなので、失敗しても試験の結果は変えない。
		}
	}
	Device(const Device&) = delete;
	Device& operator=(const Device&) = delete;

	void open(const std::string& address) {
		browser_.call("Page.navigate", {{"url", address}}, session_);
		wait("document.readyState === 'complete'");
	}
	/** 今の画面で JavaScript を動かす。値は JSON になる物だけ。人が押したのと同じ扱いにする。 */
	BrowserJson run(const std::string& expression) {
		const auto answer = browser_.call("Runtime.evaluate", {{"expression", expression}, {"awaitPromise", true}, {"returnByValue", true}, {"userGesture", true}}, session_);
		if (answer.contains("exceptionDetails")) throw std::runtime_error("script failed: " + expression + "\n" + answer.at("exceptionDetails").dump());
		return answer.at("result").value("value", BrowserJson());
	}
	/** 式が真になるまで待つ。ならなければ、そのときの画面の文字を付けて失敗する。 */
	void wait(const std::string& expression, int seconds = 15) {
		const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
		while (std::chrono::steady_clock::now() < until) {
			try {
				if (run("!!(" + expression + ")") == true) return;
			} catch (const std::runtime_error&) {
				// 画面が移る途中。
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
		throw std::runtime_error("never became true: " + expression + "\n  at " + address() + "\n  screen: " + text().substr(0, 1500));
	}
	std::string text() {
		const auto shown = run("document.body ? document.body.innerText : ''");
		return shown.is_string() ? shown.get<std::string>() : std::string();
	}
	std::string address() { return run("location.href").get<std::string>(); }
	bool shows(const std::string& words) { return text().contains(words); }
	void wait_text(const std::string& words) { wait("document.body.innerText.includes(" + quoted(words) + ")"); }
	/** 見えているボタンかリンクを、書いてある文字で押す。 */
	void press(const std::string& words) {
		const std::string find = finder(words);
		wait(find);
		run(find + ".click()");
	}
	bool offers(const std::string& words) { return run("!!(" + finder(words) + ")") == true; }
	/** 入力欄に書く。 */
	void type(const std::string& selector, const std::string& value) {
		wait("document.querySelector(" + quoted(selector) + ")");
		run("(() => { const input = document.querySelector(" + quoted(selector) + "); const own = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(input), 'value'); own.set.call(input, " +
		    quoted(value) + "); input.dispatchEvent(new Event('input', { bubbles: true })); input.dispatchEvent(new Event('change', { bubbles: true })); })()");
	}

	/** 画面に出ている画像 (alt の文字で探す) を PNG にして返す。 */
	std::string picture(const std::string& words) {
		const std::string find = "[...document.images].find(image => image.alt.includes(" + quoted(words) + ") && image.complete && image.naturalWidth)";
		wait(find);
		const auto png = run("(() => { const image = " + find + "; const canvas = document.createElement('canvas'); canvas.width = image.naturalWidth; canvas.height = image.naturalHeight; canvas.getContext('2d').drawImage(image, 0, 0); return canvas.toDataURL('image/png').split(',')[1]; })()");
		return lapilli::crypto::base64_decode(png.get<std::string>()).value();
	}
	/** 画像ファイルを選ぶ。 */
	void choose_file(const std::string& selector, const std::string& name, const std::string& contents) {
		wait("document.querySelector(" + quoted(selector) + ")");
		run("(() => { const bytes = Uint8Array.from(atob(" + quoted(lapilli::crypto::base64_encode(contents)) + "), letter => letter.charCodeAt(0)); const files = new DataTransfer(); files.items.add(new File([bytes], " + quoted(name) +
		    ", { type: 'image/png' })); const input = document.querySelector(" + quoted(selector) + "); input.files = files.files; input.dispatchEvent(new Event('change', { bubbles: true })); })()");
	}

	/** この端末のパスキーの数。 */
	std::size_t passkeys() { return credentials().size(); }
	/** これまでにパスキーを使った回数 (登録と確認の合計)。 */
	int passkey_uses() {
		int total = 0;
		for (const auto& credential : credentials()) total += credential.at("signCount").get<int>();
		return total;
	}
	/** 別の窓 (サービスが開いたログイン) へ移る。開くまで待つ。 */
	void to_new_window() {
		const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(15);
		while (std::chrono::steady_clock::now() < until) {
			const auto targets = browser_.call("Target.getTargets");
			for (const auto& target : targets.at("targetInfos")) {
				const auto id = target.at("targetId").get<std::string>();
				if (target.at("type") != "page" || target.value("browserContextId", "") != context_ || std::ranges::contains(seen_, id)) continue;
				session_ = attach(id);
				return;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
		throw std::runtime_error("no window was opened: " + browser_.call("Target.getTargets").dump());
	}
	void to_first_window() { session_ = first_; }

	static std::string quoted(const std::string& value) { return BrowserJson(value).dump(); }

private:
	static std::string finder(const std::string& words) {
		return "[...document.querySelectorAll('button, a, summary, label')].find(item => !item.disabled && item.checkVisibility() && item.innerText.replace(/\\s+/g, ' ').trim().startsWith(" + quoted(words) + "))";
	}
	BrowserJson credentials() { return browser_.call("WebAuthn.getCredentials", {{"authenticatorId", authenticators_.at(session_)}}, session_).at("credentials"); }

	std::string attach(const std::string& target) {
		seen_.push_back(target);
		const auto session = browser_.call("Target.attachToTarget", {{"targetId", target}, {"flatten", true}}).at("sessionId").get<std::string>();
		browser_.listen(session, [this, session](const std::string& method, const BrowserJson& params) { heard(method, params, session); });
		browser_.call("Page.enable", BrowserJson::object(), session);
		browser_.call("WebAuthn.enable", {{"enableUI", false}}, session);
		const auto authenticator = browser_.call("WebAuthn.addVirtualAuthenticator",
		                                         {{"options", {{"protocol", "ctap2"}, {"transport", "internal"}, {"hasResidentKey", true}, {"hasUserVerification", true}, {"isUserVerified", true}, {"automaticPresenceSimulation", true}}}}, session)
		                               .at("authenticatorId").get<std::string>();
		authenticators_[session] = authenticator;
		// 同じ端末の別の窓なので、パスキーを写す。
		if (!first_.empty()) {
			const auto kept = browser_.call("WebAuthn.getCredentials", {{"authenticatorId", authenticators_.at(first_)}}, first_).at("credentials");
			for (const auto& credential : kept) browser_.call("WebAuthn.addCredential", {{"authenticatorId", authenticator}, {"credential", credential}}, session);
		}
		BrowserJson patterns = BrowserJson::array();
		for (const auto& [address, html] : pages_) patterns.push_back({{"urlPattern", address + "*"}});
		if (!patterns.empty()) browser_.call("Fetch.enable", {{"patterns", patterns}}, session);
		return session;
	}

	void heard(const std::string& method, const BrowserJson& params, const std::string& session) {
		if (method == "Fetch.requestPaused") {
			const auto url = params.at("request").at("url").get<std::string>();
			std::string html = "<!doctype html><title>service</title>";
			for (const auto& [address, page] : pages_) {
				if (url.starts_with(address)) html = page;
			}
			browser_.tell("Fetch.fulfillRequest", {{"requestId", params.at("requestId")}, {"responseCode", 200}, {"responseHeaders", BrowserJson::array({{{"name", "Content-Type"}, {"value", "text/html; charset=utf-8"}}})}, {"body", lapilli::crypto::base64_encode(html)}}, session);
		} else if (method == "Page.javascriptDialogOpening") {
			// 「よろしいですか」には、はいと答える。
			browser_.tell("Page.handleJavaScriptDialog", {{"accept", true}}, session);
		}
	}

	Browser& browser_;
	std::map<std::string, std::string> pages_;
	std::string context_, first_, session_;
	std::vector<std::string> seen_;
	std::map<std::string, std::string> authenticators_;
};

} // namespace cr::test

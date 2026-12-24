// Domain: authentication
#pragma once
// 外部の本人確認のテストで共有するもの: Node 版の値と、決めた応答だけを返す通信の代わり。

#include <functional>
#include <map>
#include <mutex>
#include <stdexcept>

#include "app/outbound.hpp"
#include "external_samples.hpp"
#include "lapilli/json.hpp"

namespace cr::test {

using Json = lapilli::json::Json;

inline const Json& external_data() {
	static const Json data = lapilli::json::parse(external_samples);
	return data;
}

/** URL ごとに決めた応答を返す。決めていない宛先は通信の失敗。送った要求を残す。 */
// Thread-safety: thread-safe。決めた応答の関数は lock の外で呼ぶ。
class FakeNetwork {
public:
	using Handler = std::function<app::OutboundResponse(const app::OutboundRequest&)>;

	void on(const std::string& url, Handler handler) {
		const std::lock_guard lock(mutex_);
		handlers_[url] = std::move(handler);
	}
	void on(const std::string& url, int status, const Json& body) {
		on(url, [status, text = lapilli::json::stringify(body)](const app::OutboundRequest&) { return app::OutboundResponse{status, {}, text}; });
	}
	void clear() {
		const std::lock_guard lock(mutex_);
		handlers_.clear();
		sent_.clear();
	}
	std::vector<app::OutboundRequest> sent() {
		const std::lock_guard lock(mutex_);
		return sent_;
	}
	std::size_t count(const std::string& url) {
		std::size_t n = 0;
		for (const auto& request : sent()) n += request.url == url;
		return n;
	}
	app::Outbound outbound() {
		return [this](const app::OutboundRequest& request) {
			Handler handler;
			{
				const std::lock_guard lock(mutex_);
				sent_.push_back(request);
				const auto it = handlers_.find(request.url);
				if (it != handlers_.end()) handler = it->second;
			}
			if (!handler) throw std::runtime_error("connection refused");
			return handler(request);
		};
	}

private:
	std::mutex mutex_;
	std::map<std::string, Handler> handlers_;
	std::vector<app::OutboundRequest> sent_;
};

} // namespace cr::test

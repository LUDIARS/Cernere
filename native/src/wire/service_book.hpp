// Domain: service-link
// @spec サービス間の接続の API / 相手の一覧
#pragma once
// サービス間の接続に加わるサービスの台帳。DB の、有効な登録 (managed_projects)・使える鍵 (service_transport_keys)・
// つないでよい組 (relay_pairs) を 1 度に読んだ写しで、作った後は変わらない。

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "core/paseto_keys.hpp"
#include "io/pg.hpp"
#include "portus/json.hpp"
#include "portus/service_trust.hpp"

namespace cr::wire {

/** 自分の名前。token の宛先と、接続の名前に使う。 */
inline constexpr const char* own_service = "cernere";

struct LinkedService {
	std::string project_key, client_id;
	std::int64_t generation = 0; // client secret を入れ替えるたびに上がる
	std::vector<std::string> keys;
	std::vector<std::string> scopes;
	std::set<std::string, std::less<>> calls; // 呼んでよい相手
	std::string definition;                   // 登録の定義の指紋。定義が変わると変わる
	bool operator==(const LinkedService&) const = default;
};

class ServiceBook {
public:
	ServiceBook() = default;
	/** 使える鍵の無いサービスは入れない。 */
	static ServiceBook load(io::Database& db);

	[[nodiscard]] const LinkedService* find(std::string_view service) const;
	/** 登録どうしの間で、from が to を呼んでよいか。Cernere はだれからも呼べる。 */
	[[nodiscard]] bool may_call(std::string_view from, std::string_view to) const;
	/** service に渡す一覧。つなぐ組のある相手だけが入る。中身が同じなら revision も同じ。 */
	[[nodiscard]] portus::Json view(std::string_view service, const std::vector<core::paseto::VerifyKey>& signing_keys) const;
	/** Cernere 自身が相手を確かめるための一覧。鍵を登録した全部のサービスが入る。 */
	[[nodiscard]] portus::ServiceRegister own(const std::vector<core::paseto::VerifyKey>& signing_keys) const;
	bool operator==(const ServiceBook&) const = default;

private:
	std::map<std::string, LinkedService, std::less<>> services_;
};

} // namespace cr::wire

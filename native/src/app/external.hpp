#pragma once
// 外部の本人確認に使うもの一式。プロセスに 1 つで、サーバが動いている間ずっと生きている。

#include "app/outbound.hpp"
#include "app/signing_keys.hpp"

namespace cr::app {

struct External {
	explicit External(Outbound outbound) : fetch(std::move(outbound)) {}
	Outbound fetch;
	GoogleSigningKeys google_keys;
	EdgeSigningKeys edge_keys;
};

} // namespace cr::app

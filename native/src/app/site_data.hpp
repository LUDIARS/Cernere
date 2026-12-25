// Domain: site-data-transfer
// @spec 拠点間のデータ移行 (data-export / data-import)
#pragma once
// 拠点の間のデータ移行の道具 (server/scripts/site-data/、spec/setup/site-data-transfer.md)。Linux だけで動く。
//
// 止めたサービスの Postgres を 1 つの bundle (見出しの JSON + pg_dump の custom 形式) に書き出し、別の拠点で新しい DB に復元する。
// 復元先に同じ名前の DB があれば、名前を変えて残す。途中で失敗したら新しい DB を消し、元の名前へ戻す。
// 出力するのは分類した失敗・表の名前・件数だけで、接続先・パスワード・行の中身は出さない。

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "app/operator_tools.hpp"

namespace cr::app::site_data {

/** "site-data: <種類>[ (<詳細>)]"。詳細は名前・件数・終了コードだけ。 */
class SiteDataError : public operators::ToolError {
public:
	explicit SiteDataError(const std::string& code, const std::string& detail = {});
};

// ── 接続先と設定 ──

struct Target {
	std::string host, user, password, database;
	int port = 5432;
	std::optional<std::string> ssl_mode;
	/** 同じサーバ・同じ資格情報で、別の DB へ繋ぐ conninfo。 */
	std::string conninfo;
	[[nodiscard]] std::string conninfo_for(const std::string& other) const;
};
Target parse_target(const std::string& url);

/** pg_dump / pg_restore の呼び方。docker が空ならホストのもの (bin_dir があればその中)。 */
struct Tools {
	std::string bin_dir, docker, container;
	std::optional<std::string> host;
	std::optional<int> port;
	bool operator==(const Tools&) const = default;
};
Tools read_tools(const core::EnvSource& env);

struct Invocation {
	std::vector<std::string> command; // 先頭が実行ファイル。パスワードは入れない
	std::vector<std::pair<std::string, std::string>> env;
};
Invocation invocation(const std::string& tool, const Tools& tools, const Target& target, const std::string& database);

// ── 形式 ──

using RowCounts = std::map<std::string, std::int64_t>;
/** 食い違った表の説明 (5 つまで)。同じなら空。 */
std::string differences(const RowCounts& expected, const RowCounts& actual);
/** cernere → cernere_backup_20261011_123456 (UTC)。 */
std::string backup_name(const std::string& database, std::int64_t now_ms);

struct Header {
	std::int64_t created_at = 0;
	std::string server_version, database;
	RowCounts tables;
	std::string dump_sha256;
	std::int64_t dump_bytes = 0;
};
Json build_header(const Header& header);
Header validate_header(const Json& value);

// ── 手順 (DB と道具は差し替えられる) ──

struct Site {
	std::string database;
	std::function<std::string()> server_version;
	std::function<RowCounts(const std::string& database)> row_counts;
	std::function<bool(const std::string& name)> exists;
	std::function<void(const std::string& from, const std::string& to)> rename;
	std::function<void(const std::string& name)> create, drop;
	/** 新しいファイルへ書き出す。 */
	std::function<void(const std::string& path)> dump_to;
	/** path の offset から先を database に復元する。 */
	std::function<void(const std::string& database, const std::string& path, std::int64_t offset)> restore_from;
	std::function<std::int64_t()> now;
};
/** 実際の Postgres と pg_dump / pg_restore。 */
Site make_site(const core::EnvSource& env);

struct Exported {
	std::size_t tables = 0;
	std::int64_t dump_bytes = 0;
	/** 書き出したファイル全体。取り込みに渡す値になる。 */
	std::int64_t bundle_bytes = 0;
	std::string bundle_sha256;
};
Exported export_data(const std::string& output, const Site& site, core::Steps& steps = core::silent_steps());

struct Imported {
	std::size_t tables = 0;
	std::optional<std::string> backup;
};
Imported import_data(const std::string& input, const std::string& sha256, const Site& site, core::Steps& steps = core::silent_steps());

/**
 * SIGINT / SIGTERM を受けたら、動かしている道具を止めて終了コード 1 で終わる。main で 1 回呼ぶ。
 * 書き出しと取り込みの間は、作りかけのファイルと DB を片付けてから interrupted で終わる。もう一度受けたら、すぐ終わる。
 */
void stop_tools_on_signal();
/** 動いている書き出しか取り込みを、後始末をしてから interrupted で終わらせる。待たずに戻る。どのスレッドからも呼べる。 */
void request_stop();

} // namespace cr::app::site_data

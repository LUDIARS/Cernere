// Domain: persistence-migration
// @spec Cernere サーバの C++ 移植 — 調査・棚卸しと対応表 / 2. 内部の仕組みの棚卸し / 2.4 migration
#pragma once
// migration の SQL の分割と冪等スキップ判定 (server/src/db/migration-files.ts の移植。規則は同じ)。

#include <string>
#include <string_view>
#include <vector>

namespace cr::core::sql {

/**
 * SQL テキストを文に分ける。'...' ('' は escape)・"..."・$tag$...$tag$・-- 行コメント・
 * ネストするブロックコメントの中の ';' では切らない。各文の先頭の空行と -- 行を除き、前後の空白を落とす。空の文は捨てる。
 */
std::vector<std::string> split_statements(std::string_view sql_text);

/** 「既に存在する」系の SQLSTATE (42P07 / 42701 / 42710 / 42P06 / 42P04 / 23505 / 42P16)。 */
bool is_ignorable_migration_error(std::string_view sqlstate);

/** "001_initial.sql" → "001_initial" (最初の ".sql" を取る。Node の file.replace(".sql", "") と同じ)。 */
std::string migration_version(std::string_view file);

} // namespace cr::core::sql

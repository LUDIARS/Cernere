// Domain: mcp-oauth
// @spec サービス別 MCP OAuth / 認可と更新 / 端末鍵とチャレンジの形式
#pragma once
// MCP の refresh を端末の鍵に結び付ける暗号文 (mcp-oauth/challenge-crypto.ts)。
// ECDH P-256 + HKDF-SHA256 + AES-256-GCM。端末の秘密鍵を持つ側だけが平文を読める。

#include <string>
#include <string_view>

#include "lapilli/json.hpp"

struct evp_pkey_st;

namespace cr::core::mcp_challenge {

inline constexpr const char* algorithm = "ECDH-P256-HKDF-SHA256-AES256GCM";

/**
 * encryptMcpRefreshChallenge。device_public_key は正準な P-256 SPKI の base64url。
 * 使い捨ての鍵と iv は毎回作る。失敗は std::runtime_error。
 */
lapilli::json::Json encrypt(std::string_view plaintext, const std::string& challenge_id, const std::string& device_id,
                            const std::string& client_id, const std::string& device_public_key);

/** decryptMcpRefreshChallenge (端末側。サーバは使わず、テストが Node 版との一致を確かめるのに使う)。 */
std::string decrypt(const lapilli::json::Json& challenge, const std::string& client_id, evp_pkey_st* device_private_key);

} // namespace cr::core::mcp_challenge

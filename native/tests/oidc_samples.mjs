// OIDC / MCP の Node 版の値。server の純粋な関数をそのまま動かし、jsonwebtoken 9.0.3 (server の lock と同じ版) で署名する。
//   NODE_PATH=<jsonwebtoken を入れた node_modules> node native/tests/oidc_samples.mjs > native/tests/oidc_samples.hpp
// RSA の秘密鍵は書き出さない。端末の鍵は RFC 5903 §8.1 の公開の試験値。
import { createPrivateKey, createPublicKey, generateKeyPairSync } from "node:crypto";
import { readFileSync } from "node:fs";
import { createRequire, stripTypeScriptTypes } from "node:module";

const jwt = createRequire(process.env.NODE_PATH + "/")("jsonwebtoken");
const source = (path) => readFileSync(new URL("../../server/src/" + path, import.meta.url), "utf8")
  .split("\n").filter((line) => !/augur-inject|^import |^export \{/.test(line)).join("\n");
const load = (code) => import("data:text/javascript;base64," + Buffer.from(stripTypeScriptTypes(code)).toString("base64"));

const policy = await load(source("mcp-oauth/policy.ts"));
const issuer = "https://cernere.example.com";
const scopes = await load(`const config = ${JSON.stringify({ oidcIssuer: issuer })};
const MCP_CHALLENGE_PATH = ${JSON.stringify(policy.MCP_CHALLENGE_PATH)};\n` + source("oidc/scopes.ts"));
const provider = readFileSync(new URL("../../server/src/oidc/provider.ts", import.meta.url), "utf8");
const { appendQuery } = await load(provider.slice(provider.indexOf("function appendQuery("), provider.indexOf("/**\n * RP へ渡す利用者"))
  + "\nexport { appendQuery };");
const challenge = await import("data:text/javascript;base64," + Buffer.from(stripTypeScriptTypes(
  readFileSync(new URL("../../server/src/mcp-oauth/challenge-crypto.ts", import.meta.url), "utf8"))).toString("base64"));

// ── 署名 ──
const rsa = generateKeyPairSync("rsa", { modulusLength: 2048 });
const kid = "oidc-fixture";
const user = { id: "aaaaaaaa-0000-4000-8000-000000000001", email: "a@example.com", displayName: "日本 太郎", login: "alice",
  avatarUrl: "https://example.com/a.png", hasVerifiedIdentity: true };
const claims = { ...scopes.buildClaims(user, ["openid", "email", "profile"], issuer), iss: issuer, aud: "oidc_client", nonce: "n/\"1" };
const token = jwt.sign({ ...claims, iat: 1_700_000_000 }, rsa.privateKey, { algorithm: "RS256", keyid: kid, expiresIn: 3600 });

// ── claims ──
const without = (patch) => ({ ...user, ...patch });
const cases = [[user, ["openid"]], [user, ["openid", "email"]], [without({ hasVerifiedIdentity: false }), ["email"]],
  [without({ email: null }), ["openid", "email"]], [without({ email: null }), ["openid"]],
  [without({ displayName: "", avatarUrl: null }), ["openid", "profile"]]];

// ── MCP ──
const hosts = ["claude.ai", "chatgpt.com", "localhost", "127.0.0.1", "frontend.example", "issuer.example"];
const redirects = ["https://claude.ai/cb", "https://CHATGPT.COM/cb", "http://127.0.0.1:8372/cb", "http://localhost/cb?x=1",
  "https://frontend.example/cb", "https://issuer.example", "https://claude.ai?x", "https://claude.ai.evil.test/cb", "https://claude.ai@evil.test/cb",
  "https://@claude.ai/cb", "https://claude.ai/cb#", "https://claude.ai\\@example.test/cb", "http://claude.ai/cb", "http://127.1/cb",
  "http://2130706433/cb", "https://%63laude.ai/cb", "https:///claude.ai/cb", " https://claude.ai/cb", "https://claude.ai:443/cb",
  "https://claude.ai:99999/cb", "ftp://claude.ai/cb", "https://claude.ai/a b", "claude.ai/cb", ""];
const resources = ["https://service.example/mcp", "https://service.example/mcp#", "http://service.example/mcp", "https://u@service.example/mcp",
  "https://service.example/a b", "https://service.example\\mcp", "not a url", "https://service.example/" + "x".repeat(2048)];
const permissions = ["mcp:dashboard:read", "mcp:dash_board-1:write", "MCP:a:b", "mcp:a", "mcp:a:b:c", "1mcp:a:b", "mcp::b", "openid", "mcp:a:b\n"];

const point = "04dad0b65394221cf9b051e1feca5787d098dfe637fc90b9ef945d0c37725811805271a0461cdb8252d61f1c456fa3e59ab1f45b33accf5f58389e0577b8990bb3";
const deviceKey = createPrivateKey({ format: "jwk", key: { kty: "EC", crv: "P-256",
  d: Buffer.from("c88f01f510d9ac3f70a292daa2316de544e9aab8afe84049c62a9c57862d1433", "hex").toString("base64url"),
  x: Buffer.from(point.slice(2, 66), "hex").toString("base64url"), y: Buffer.from(point.slice(66), "hex").toString("base64url") } });
const devicePublic = createPublicKey(deviceKey).export({ format: "der", type: "spki" }).toString("base64url");
const plaintext = "cernere-mcp-refresh:" + "p".repeat(43);

const query = [["https://app.example/cb", { code: "c+/= &", state: "日本 s" }], ["https://app.example/cb?a=1&state=old&state=older&b=%20x", { code: "c", state: "new" }],
  ["https://APP.example:443", { error: "access_denied", state: "" }], ["http://localhost:3000/cb?keep=~%21", { code: "1" }],
  ["https://app.example/cb?keep=~%21", { state: "" }]];

const data = {
  issuer, kid, jwk: rsa.publicKey.export({ format: "jwk" }), claims, token,
  discovery: scopes.discoveryDocument(),
  claimCases: cases.map(([u, scope]) => ({ user: u, scope, claims: scopes.buildClaims(u, scope, issuer) })),
  scopeCases: ["openid email offline_access profile", "", " \t openid\nopenid ", "email"].map((raw) => ({ raw, out: scopes.parseScope(raw) })),
  hosts, redirects: redirects.map((uri) => ({ uri, ok: policy.allowedDcrRedirect(uri, new Set(hosts)) })),
  resources: resources.map((uri) => ({ uri, ok: policy.isMcpResource(uri) })),
  permissions: permissions.map((key) => ({ key, ok: policy.MCP_PERMISSION.test(key) })),
  query: query.map(([base, params]) => ({ base, params, url: appendQuery(base, params) })),
  challenge: { devicePublic, plaintext, clientId: "client-id",
    envelope: challenge.encryptMcpRefreshChallenge(plaintext, "challenge-id", "device-id", "client-id", devicePublic) },
};
console.log('// Domain: oidc-provider\n// Generated by oidc_samples.mjs\n#pragma once\n#include <string_view>\n// 1 つの文字列リテラルの長さの上限を避けて分ける。');
const text = JSON.stringify(data, null, 1);
const parts = text.match(/[\s\S]{1,8000}/g);
console.log("inline constexpr std::string_view oidc_samples =\n" + parts.map((part) => '    R"node(' + part + ')node"').join("\n") + ";");

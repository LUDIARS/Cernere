// NODE_PATH=<zod 4.5.4 を入れた node_modules> node native/tests/parity_samples.mjs > native/tests/parity_samples.hpp
// server の純粋な判定 (定義の検査・操作の分類・送り先・端末の表示名・共有列の宣言) をそのまま動かして答えを書き出す。
import { existsSync, readFileSync } from "node:fs";
import { createRequire, registerHooks, stripTypeScriptTypes } from "node:module";
import { pathToFileURL } from "node:url";
import { print } from "./node_reference.mjs";

const root = new URL("../../server/", import.meta.url);
const zod = pathToFileURL(createRequire(import.meta.url).resolve("zod")).href;
registerHooks({
  resolve(specifier, context, next) {
    if (context.parentURL?.startsWith(root.href)) {
      if (specifier === "zod") return next(zod, context);
      if (specifier.startsWith(".") && specifier.endsWith(".js")) {
        const ts = new URL(specifier.slice(0, -3) + ".ts", context.parentURL);
        if (existsSync(ts)) return { url: ts.href, shortCircuit: true };
      }
    }
    return next(specifier, context);
  },
  load(url, context, next) {
    if (!url.startsWith(root.href) || !url.endsWith(".ts")) return next(url, context);
    const source = readFileSync(new URL(url), "utf8").split("\n").filter((line) => !line.includes("augur-inject")).join("\n");
    return { shortCircuit: true, format: "module", source: stripTypeScriptTypes(source, { mode: "transform" }) };
  },
});
const server = (path) => import(new URL("src/" + path + ".ts", root));

// ── 定義の検査 (列の名前は、Node 版では列を作るときに見る) ──
const { projectDefinitionSchema } = await server("project/schema");
const { assertSafeIdentifier } = await server("project/identifier");
const named = (definition) => Object.keys(definition.user_data?.columns ?? {}).every((name) => {
  try { assertSafeIdentifier(name, "column"); return true; } catch { return false; }
});
const column = (extra = {}) => ({ type: "text", module: "m", ...extra });
const columns = (value) => ({ user_data: { columns: value } });
const op = (extra = {}) => ({ service_operations: [{ action: "media.write", risk: "important", permissions: ["service_operation.media.write"], ...extra }] });
const upload = { maximumBytes: 2147483648, timeoutSeconds: 300 };
const access = (extra = {}) => ({ profile_access: { users: "all", read: ["email"], write: [], ...extra } });
const share = (...items) => ({ ...columns({ shared_a: column(), shared_b: column({ _deleted: true }) }), data_sharing: items });
const user = "ABCDEF01-0000-4000-8000-000000000001";
const definitions = [
  {}, { unknown_field: 1 }, { project: { name: "" } }, { project: { name: 5 } }, { project: { name: "N", description: null } }, { project: { name: "N", description: "D", extra: 1 } },
  ...["discord_id", "Grade2", "_private", "a".repeat(63), "a".repeat(64), "", "2fa", "a\"b", "a b", "a-b", "a;b", "名前", "user", "Drop", "TABLE"].map((name) => columns({ [name]: column() })),
  columns([]), columns(null), { user_data: {} }, { user_data: null }, columns({ c_type: { type: "varchar", module: "m" } }), columns({ c_mod: column({ module: "" }) }), columns({ c_nomod: { type: "text" } }),
  columns({ c_null: column({ nullable: false }) }), columns({ c_nullx: column({ nullable: "yes" }) }), columns({ c_desc: column({ description: 5 }) }), columns({ c_del: column({ _deleted: "x" }) }),
  columns({ c_def: column({ default_value: "x" }) }), columns({ c_defbad: column({ type: "integer", default_value: "x" }) }), columns({ c_defnum: column({ type: "integer", default_value: 5 }) }), columns({ c_extra: column({ extra: 1 }) }),
  ...["text", "integer", "bigint", "boolean", "timestamp", "json", "uuid"].map((type) => columns({ ["t_" + type]: column({ type }) })),
  ...["http://localhost:3000", "https://a.example/x?y", "ftp://a", "a.example", "", "http://", "javascript:x", " https://a.example "].map((url) => ({ endpoint: { url } })), { endpoint: {} }, { endpoint: null },
  { endpoint: { url: "https://a.example", frontend_url: "https://b.example", same_server: true, bridge_path: "/x", extra: 1 } }, { endpoint: { url: "https://a.example", frontend_url: "x" } }, { endpoint: { url: "https://a.example", same_server: "x" } }, { endpoint: { url: "https://a.example", bridge_path: 1 } },
  share({ project_key: "p" }), share({ project_key: "p", access: "readwrite", modules: ["m"], columns: ["shared_a"], description: "d", extra: 1 }), share({ project_key: "p", columns: [] }), share({ project_key: "" }), share({}), share({ project_key: "p", access: "write" }),
  share({ project_key: "p" }, { project_key: "p" }), share({ project_key: "p", columns: ["shared_a", "shared_a"] }), share({ project_key: "p", columns: ["shared_b"] }), share({ project_key: "p", columns: ["nope"] }), share({ project_key: "p", columns: [""] }), share({ project_key: "p", modules: [1] }), { data_sharing: {} },
  { identity_claims: ["discord_id", "discord_username"] }, { identity_claims: ["email"] }, { identity_claims: "discord_id" }, { identity_claims: [] },
  ...["face-consent:read", "a:b", "A:b", "a", "a:b:c", "1a:b", "a:" + "b".repeat(62), "a:" + "b".repeat(63), "a:b\n"].map((scope) => ({ service_scopes: [scope] })), { service_scopes: [5] },
  access(), access({ users: [user] }), access({ users: ["x"] }), access({ users: [] }), access({ users: "none" }), access({ read: ["login", "displayName", "email", "avatarUrl", "role", "bio", "roleTitle", "expertise", "hobbies"] }), access({ read: ["password"] }), access({ write: ["displayName", "avatarUrl", "bio", "roleTitle", "expertise", "hobbies"] }), access({ write: ["email"] }), access({ write: ["role"] }), access({ read: ["bio", "bio"] }), access({ extra: 1 }), { profile_access: { users: "all" } }, { profile_access: null },
  { onsite_mfa: { required: true, min_assurance: "high" } }, { onsite_mfa: { required: false, min_assurance: "medium", allowed_place_ids: ["a:b.c-d_e"] } }, { onsite_mfa: { required: true, min_assurance: "low" } }, { onsite_mfa: { required: true, min_assurance: "high", allowed_place_ids: [] } }, { onsite_mfa: { required: true, min_assurance: "high", allowed_place_ids: ["a b"] } },
  { onsite_mfa: { required: true, min_assurance: "high", allowed_place_ids: ["a".repeat(129)] } }, { onsite_mfa: { required: true, min_assurance: "high", extra: 1 } }, { onsite_mfa: { min_assurance: "high" } }, { onsite_mfa: { required: true } },
  op(), op({ risk: "read", permissions: ["identity.basic"] }), op({ risk: "sensitive_read", permissions: ["identity.basic"] }), op({ permissions: ["identity.basic"] }), op({ risk: "sensitive_read", permissions: ["profile.email"] }), op({ risk: "safe_get" }), op({ permissions: [] }), op({ permissions: [""] }), op({ permissions: ["x".repeat(200)] }), op({ permissions: ["x".repeat(201)] }),
  op({ permissions: Array.from({ length: 65 }, (_, i) => "p" + i) }), op({ action: "a" }), op({ action: "1a" }), op({ action: "a b" }), op({ action: "a".repeat(128) }), op({ action: "a".repeat(129) }), op({ extra: 1 }), op({ upload }), op({ upload, risk: "read" }), op({ upload: { ...upload, maximumBytes: upload.maximumBytes + 1 } }), op({ upload: { ...upload, timeoutSeconds: 301 } }), op({ upload: { ...upload, timeoutSeconds: 0 } }), op({ upload: { ...upload, maximumBytes: 1.5 } }), op({ upload: { maximumBytes: 1 } }), op({ upload: { ...upload, extra: 1 } }),
  { service_operations: [...op().service_operations, ...op().service_operations] }, { service_operations: {} }, { service_operations: [null] },
  ...["off", "warn", "enforce", "strict", null].map((consent_mode) => ({ consent_mode })), { composite_origins: ["https://a.example", "https://b.example"] }, { composite_origins: "https://a.example" }, { composite_origins: [5] }, { composite_origins: Array.from({ length: 101 }, (_, i) => `https://a${i}.example`) }, { hub_url: 5 }, { hub_url: "https://hub.example" },
].map((input) => {
  const parsed = projectDefinitionSchema.safeParse({ ...input, project: { key: "parity", name: "Parity", ...input.project } });
  const ok = parsed.success && named(parsed.data);
  return { input, ok, ...(ok ? { stored: parsed.data } : {}) };
});

// ── 操作の分類 ──
const { requireServiceOperationPolicy } = await server("project/service-operation-policy");
const policies = [
  {}, null, { service_operations: [] }, op(), op({ upload }), op({ risk: "read", permissions: ["identity.basic"] }), op({ permissions: ["identity.basic"] }), op({ risk: "safe_get" }), op({ extra: 1 }), op({ upload, risk: "read" }), op({ permissions: [] }),
  { service_operations: [...op().service_operations, ...op().service_operations] }, { service_operations: [...op().service_operations, { action: "other" }] }, { service_operations: [...op().service_operations, ...op({ action: "other.read", risk: "read", permissions: ["identity.basic"] }).service_operations] },
].map((definition) => {
  try { return { definition, policy: requireServiceOperationPolicy(definition, "media.write") }; }
  catch (e) { return { definition, error: e.message }; }
});

// ── 送り先と端末の表示名 ──
const { isOriginAllowed, isCompositeOrigin } = await server("project/composite-origin-policy");
const allowed = ["https://svc.example.com", "http://localhost:3000"];
const targets = ["https://svc.example.com", "https://svc.example.com/cb?x=1#f", "https://SVC.example.com/", "https://svc.example.com:443/", "https://svc.example.com:8443", "http://svc.example.com", "https://evil.example", "https://svc.example.com.evil.example", "https://svc.example.com@evil.example", "https://u:p@svc.example.com", "https://u@svc.example.com",
  "http://localhost:3000/x", "http://localhost:3001", "javascript:alert(1)", "data:text/html,x", "file:///etc/passwd", "//svc.example.com", "/x", "", "not a url", " https://svc.example.com", "https:\\\\svc.example.com"];
const origins = ["https://a.example", "https://a.example/", "https://a.example:8443", "https://a.example:443", "https://A.example", "https://a.example/x", "https://u@a.example", "https://*.example", "http://a.example", "https://localhost", "https://localhost:3000", "https://x.localhost", "https://127.0.0.1", "https://127.9.9.9:1", "https://[::1]", "https://[::2]", "https://10.0.0.1", "http://localhost:3000", "ws://a.example", "null", "", "x", 5, null, "https://日本.example", "https://xn--wgv71a.example"];
const { summarizeUserAgent } = await server("lib/user-agent-summary");
const mozilla = "Mozilla/5.0 ";
const agents = ["", "curl/8", "x".repeat(200), mozilla + "(iPhone; CPU iPhone OS 17_0 like Mac OS X) AppleWebKit/605 Version/17.0 Mobile/15E148 Safari/604.1", mozilla + "(iPhone; CPU iPhone OS 17_0 like Mac OS X) CriOS/120 Mobile Safari/604.1", mozilla + "(iPad; CPU OS 17_0 like Mac OS X) FxiOS/120 Safari/605",
  mozilla + "(iPod touch; CPU iPhone OS 12) Safari/604", mozilla + "(Linux; Android 14; Pixel 8) Chrome/120 Mobile Safari/537.36", mozilla + "(Linux; Android 14; SM) SamsungBrowser/23.0 Chrome/115 Safari/537.36", mozilla + "(Windows NT 10.0; Win64; x64) Chrome/120 Safari/537.36 Edg/120", mozilla + "(Windows NT 10.0) Chrome/120 Safari/537.36 OPR/106",
  "Opera/9.80 (Windows NT 6.1)", mozilla + "(X11; Linux x86_64; rv:120.0) Gecko/20100101 Firefox/120.0", mozilla + "(X11; CrOS x86_64) Chrome/120 Safari/537.36", mozilla + "(Macintosh; Intel Mac OS X 10_15) Version/17 Safari/605", mozilla + "(Windows NT 10.0)", "Chrome/1", "Edge/18"];

// ── 共有を受けている列の宣言 (tests/signup-fields/fixtures.ts と同じ定義) ──
const { validateSignupFieldsDeclaration } = await server("signup-fields/declaration");
const fixtures = await import(new URL("tests/signup-fields/fixtures.ts", root));
const source = fixtures.sharedProfile, wide = { ...source, dataSharing: [{ project_key: "EducationLab", modules: ["profile", "private"], access: "readwrite" }] };
const field = (name, extra = {}) => ({ version: 1, fields: [{ project: "vantan_user", column: name, label: "項目", input: "text", ...extra }] });
const own = { version: 1, fields: [{ project: "EducationLab", column: "affiliation", label: "所属", input: "text" }] };
const twice = { version: 1, fields: [{ column: "affiliation", label: "所属", input: "text" }, { project: "vantan_user", column: "name", label: "名前", input: "text" }, { project: "vantan_user", column: "name", label: "名前", input: "text" }] };
const conditional = { version: 2, fields: [{ project: "vantan_user", column: "name", label: "種別", required: true, input: "tabs", options: [{ value: "member", label: "会員" }] },
  { project: "vantan_user", column: "note", label: "備考", input: "text", visible_when: { column: "name", value: "member" } }] };
const sharing = [
  ["EducationLab", fixtures.sharedDeclaration], ["glab", fixtures.sharedDeclaration], ["Other", fixtures.sharedDeclaration], ["aedilis", fixtures.sharedDeclaration], ["glab", field("grade", { input: "number" })], ["EducationLab", field("grade", { input: "number" })], ["EducationLab", field("note")],
  ["EducationLab", field("nope")], ["EducationLab", field("old_title")], ["EducationLab", fixtures.sharedDeclaration, null], ["EducationLab", field("name", { input: "number" })], ["EducationLab", own], ["EducationLab", twice],
  ["EducationLab", { version: 1, fields: [...fixtures.declaration.fields.filter((f) => f.column !== "grade"), ...fixtures.sharedDeclaration.fields] }], ["EducationLab", conditional, wide], ["EducationLab", { version: 1, fields: [{ column: "bio", label: "x", input: "text", required: true }] }], ["EducationLab", { version: 1, fields: [{ column: "legacy", label: "x", input: "text" }] }],
].map(([key, declaration, from = source]) => {
  const result = validateSignupFieldsDeclaration(declaration, fixtures.columns, fixtures.consent, null, { ownKey: key, sources: { vantan_user: from } });
  return { key, declaration, source: from && { user_data: { columns: from.columns }, data_sharing: from.dataSharing }, errors: result.ok ? [] : result.errors };
});

print("parity_samples", "parity_samples.mjs", "native-live-verification", {
  definitions, policies,
  allowed, targets: targets.map((target) => ({ target, ok: isOriginAllowed(target, allowed) })),
  origins: origins.map((value) => ({ value, ok: isCompositeOrigin(value, "svc"), test: isCompositeOrigin(value, "cernere-test", true), other: isCompositeOrigin(value, "svc", true) })),
  agents: agents.map((agent) => ({ agent, label: summarizeUserAgent(agent) })),
  own: { user_data: { columns: fixtures.columns }, consent: fixtures.consent }, sharing,
});

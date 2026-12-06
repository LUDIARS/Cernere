import type uWS from "uWebSockets.js";
import { createHash, generateKeyPairSync } from "node:crypto";
import { beforeEach, describe, expect, it, vi } from "vitest";
import { mcpConnectors, mcpGrants, mcpRefreshTokens } from "../../src/db/schema.js";
import { handleMcpOidcPost, handleOidcToken } from "../../src/http/oidc-handler.js";
import { approveAuthorization, createAuthorization, getConsentInfo } from "../../src/oidc/provider.js";
import { decryptMcpRefreshChallenge, type McpRefreshChallenge } from "../../src/mcp-oauth/challenge-crypto.js";
import { tokenHash, type McpGrant, type McpTokenResponse } from "../../src/mcp-oauth/token-store.js";
import { verifyProjectSecret } from "../../src/project/credentials.js";

const data = vi.hoisted(() => ({
  user: "11111111-1111-4111-8111-111111111111",
  device: "22222222-2222-4222-8222-222222222222",
  client: "oidc-public",
  grantId: "33333333-3333-4333-8333-333333333333",
  connector: {
    connectorId: "44444444-4444-4444-8444-444444444444",
    projectKey: "dashboard", resource: "https://dashboard.example/mcp", isActive: true,
    allowedPermissions: ["mcp:dashboard:read", "mcp:dashboard:write"],
    accessTokenTtlSec: 1800, refreshTokenTtlSec: 2592000, requireDeviceChallenge: true, clientId: null,
  },
  grant: null as McpGrant | null,
  selectedToken: "",
  tokens: new Map<string, typeof mcpRefreshTokens.$inferSelect>(),
  redis: new Map<string, { value: string; exp: number }>(),
  lockedRead: vi.fn(),
  register: vi.fn(),
  publicKey: "",
  userActive: true,
  deviceActive: true,
  writeAccessFails: false,
  readAccessFails: false,
  transactionTail: Promise.resolve(),
}));

vi.mock("../../src/db/connection.js", () => {
  const queries = {
    select: () => ({
      from: (table: unknown) => ({
        where: () => ({
          for: async (lock: string) => {
            data.lockedRead(lock);
            return table === mcpConnectors ? [data.connector] : data.grant ? [{ ...data.grant }] : [];
          },
          limit: async () => {
            if (table !== mcpRefreshTokens) throw new Error("Unexpected DB read");
            return data.tokens.has(data.selectedToken) ? [{ ...data.tokens.get(data.selectedToken) }] : [];
          },
        }),
      }),
    }),
    insert: (table: unknown) => ({
      values: (values: Record<string, unknown>) => {
        if (table === mcpGrants) {
          data.grant = { deviceId: null, revokedAt: null, ...values, grantId: data.grantId } as McpGrant;
          return { returning: async () => [{ id: data.grantId }] };
        }
        if (table === mcpRefreshTokens) {
          const row = { usedAt: null, ...values } as typeof mcpRefreshTokens.$inferSelect;
          data.tokens.set(row.tokenHash, row);
          return Promise.resolve();
        }
        throw new Error("Unexpected DB insert");
      },
    }),
    update: (table: unknown) => ({
      set: (patch: Record<string, unknown>) => ({
        where: () => {
          if (table === mcpRefreshTokens) {
            Object.assign(data.tokens.get(data.selectedToken) ?? {}, patch);
            return Promise.resolve();
          }
          Object.assign(data.grant ?? {}, patch);
          return { then: (resolve: () => void) => resolve(), returning: async () => [{ accessHash: data.grant?.accessTokenHash }] };
        },
      }),
    }),
  };
  return { db: {
    ...queries,
    transaction: async <T>(op: (tx: typeof queries) => Promise<T>): Promise<T> => {
      const run = data.transactionTail.then(async () => {
        const previousGrant = data.grant && { ...data.grant };
        const previousTokens = [...data.tokens].map(([key, row]) => [key, { ...row }] as const);
        try { return await op(queries); }
        catch (err) {
          data.grant = previousGrant;
          data.tokens = new Map(previousTokens);
          throw err;
        }
      });
      data.transactionTail = run.then(() => undefined, () => undefined);
      return run;
    },
  } };
});

vi.mock("../../src/redis.js", () => {
  const get = (key: string): string | null => {
    const row = data.redis.get(key);
    return row && row.exp > Date.now() ? row.value : null;
  };
  return {
    checkRateLimit: async () => {},
    redis: {
      async get(key: string) {
        if (key.startsWith("mcp:oauth:access:") && data.readAccessFails) throw new Error("Redis unavailable");
        return get(key);
      },
      async set(key: string, value: string, _mode: "EX", ttl: number) {
        if (key.startsWith("mcp:oauth:access:") && data.writeAccessFails) throw new Error("Redis unavailable");
        data.redis.set(key, { value, exp: Date.now() + ttl * 1000 });
      },
      async del(key: string) { data.redis.delete(key); },
      async getdel(key: string) {
        const value = get(key);
        data.redis.delete(key);
        return value;
      },
    },
  };
});

vi.mock("../../src/oidc/clients.js", () => ({
  registerClient: (...args: unknown[]) => data.register(...args),
  getClientByClientId: async (clientId: string) => ({
    clientId, isActive: true, mcpOnly: true, scopes: [],
    name: "MCP client", tokenEndpointAuthMethod: "none",
    redirectUris: ["https://claude.ai/cb"],
  }),
  isRedirectUriAllowed: (client: { redirectUris: string[] }, uri: string) => client.redirectUris.includes(uri),
}));

vi.mock("../../src/mcp-oauth/connectors.js", async (original) => ({
  ...await original<typeof import("../../src/mcp-oauth/connectors.js")>(),
  selectMcpConnector: async (_client: unknown, resource: string, project?: string) =>
    data.connector.isActive && data.connector.resource === resource && (!project || project === data.connector.projectKey)
      ? data.connector : null,
  currentMcpConnector: async () => data.connector.isActive ? data.connector : null,
}));

vi.mock("../../src/auth/user-session-state.js", () => ({
  currentUserSessionState: async () => ({ sub: data.user, role: "general", authEpoch: 0, mfaRevision: 0 }),
  assertUserSessionCurrent: async () => {},
}));

vi.mock("../../src/federation/subject.js", () => ({
  requireServiceAccess: async () => ({ subject: data.user }),
}));

vi.mock("../../src/enterprise/oidc-policy.js", () => ({
  checkOidcAuthentication: async () => ({}),
  enterpriseOidcClaims: () => ({}),
}));

vi.mock("../../src/mcp-oauth/devices.js", () => ({
  readMcpDevice: async (device: string, user: string) => data.deviceActive && device === data.device && user === data.user
    ? data.publicKey : null,
}));

vi.mock("../../src/mcp-oauth/grant-state.js", async (original) => ({
  ...await original<typeof import("../../src/mcp-oauth/grant-state.js")>(),
  findRefresh: async (hash: string, clientId: string, tx?: unknown) => {
    if (tx) data.selectedToken = hash;
    const token = data.tokens.get(hash);
    return token && data.grant?.clientId === clientId ? { token: { ...token }, grant: { ...data.grant } } : null;
  },
  findAccess: async (hash: string) => data.grant?.accessTokenHash === hash ? { ...data.grant } : null,
  currentMcpGrant: async (grant: McpGrant) => grant.revokedAt || !data.connector.isActive || !data.userActive
    || (grant.deviceId && !data.deviceActive) ? null : {
      connector: data.connector, identity: { subject: data.user, displayName: "User", role: "general" },
    },
  loadMcpCallingProject: async (client: string) =>
    ["dashboard", "foreign"].includes(client) ? { key: client, credentialHash: "stored-secret-hash" } : null,
}));

vi.mock("../../src/project/credentials.js", () => ({ verifyProjectSecret: vi.fn() }));

const REDIRECT = "https://claude.ai/cb";
const verifier = "x".repeat(43);
const codeChallenge = createHash("sha256").update(verifier).digest("base64url");
const key = generateKeyPairSync("ec", { namedCurve: "prime256v1" });
const params = () => new URLSearchParams({
  response_type: "code", redirect_uri: REDIRECT, client_id: data.client, resource: data.connector.resource,
  target_project_key: data.connector.projectKey, scope: "mcp:dashboard:read mcp:dashboard:write mcp:other:read",
  code_challenge: codeChallenge, code_challenge_method: "S256", state: "keep-state",
});
const session = () => ({ sub: data.user, authEpoch: 0, role: "general" });

type Response = { status: string; headers: Record<string, string>; body: Record<string, unknown> };
function post(route: "token" | "register" | "introspect" | "challenge" | "revoke", body: Record<string, unknown> | URLSearchParams, auth = ""): Promise<Response> {
  const type = body instanceof URLSearchParams ? "application/x-www-form-urlencoded" : "application/json";
  const bytes = new TextEncoder().encode(body instanceof URLSearchParams ? body.toString() : JSON.stringify(body));
  return new Promise((resolve) => {
    const headers: Record<string, string> = {};
    let status = "200 OK";
    const res = {
      writeStatus(value: string) { status = value; return this; },
      writeHeader(name: string, val: string) { headers[name.toLowerCase()] = val; return this; },
      cork(cb: () => void) { cb(); return this; },
      end(value?: string) { resolve({ status, headers, body: value ? JSON.parse(value) : {} }); return this; },
      onAborted() { return this; },
      onData(cb: (data: ArrayBuffer, isLast: boolean) => void) { queueMicrotask(() => cb(bytes.buffer, true)); return this; },
      getRemoteAddressAsText() { return new TextEncoder().encode("127.0.0.1").buffer; },
    } as unknown as uWS.HttpResponse;
    const req = { getHeader: (name: string) => ({ "content-type": type, authorization: auth })[name] ?? "" } as uWS.HttpRequest;
    if (route === "token") handleOidcToken(res, req);
    else handleMcpOidcPost(route, res, req);
  });
}

async function authorize() {
  const outcome = await createAuthorization(params());
  if (outcome.kind !== "consent") throw new Error(outcome.url);
  const { redirectTo } = await approveAuthorization(outcome.requestId, data.user, undefined, session(), undefined,
    ["mcp:dashboard:read", "mcp:other:read"]);
  return new URL(redirectTo).searchParams.get("code")!;
}

const codeRequest = (code: string) => new URLSearchParams({
  grant_type: "authorization_code", code, client_id: data.client, code_verifier: verifier,
  redirect_uri: REDIRECT, resource: data.connector.resource,
});

async function issue() {
  const response = await post("token", codeRequest(await authorize()));
  expect(response.status).toBe("200 OK");
  expect(response.body).toMatchObject({ expires_in: 1800, token_type: "Bearer", scope: "mcp:dashboard:read" });
  expect(response.body).not.toHaveProperty("id_token");
  expect(response.body.access_token).toMatch(/^crma_[A-Za-z0-9_-]{43}$/);
  expect(response.body.refresh_token).toMatch(/^crmr_[A-Za-z0-9_-]{43}$/);
  return response.body as unknown as McpTokenResponse;
}

const refresh = (token: string, options: Record<string, string> = {}) =>
  post("token", { grant_type: "refresh_token", client_id: data.client, refresh_token: token, ...options });
const challenge = (token: string, device = data.device) =>
  post("challenge", { client_id: data.client, device_id: device, refresh_token: token });
const inspect = (token: string, project = "dashboard", resource = data.connector.resource, secret = "service-secret") =>
  post("introspect", { token, resource }, "Basic " + Buffer.from(project + ":" + secret).toString("base64"));

function answer(body: Record<string, unknown>): Record<string, string> {
  const envelope = body as unknown as McpRefreshChallenge;
  return { device_id: data.device, challenge_id: envelope.challenge_id,
    challenge_response: decryptMcpRefreshChallenge(envelope, data.client, key.privateKey) };
}

beforeEach(() => {
  data.grant = null;
  data.tokens.clear();
  data.redis.clear();
  data.lockedRead.mockClear();
  data.register.mockReset().mockResolvedValue({
    client: { clientId: data.client, createdAt: new Date().toISOString(), redirectUris: [REDIRECT] }, clientSecret: null,
  });
  data.publicKey = key.publicKey.export({ format: "der", type: "spki" }).toString("base64url");
  data.userActive = true;
  data.deviceActive = true;
  data.connector.isActive = true;
  data.connector.requireDeviceChallenge = true;
  data.writeAccessFails = false;
  data.readAccessFails = false;
  vi.mocked(verifyProjectSecret).mockImplementation(async (secret) => secret === "service-secret");
});

describe("MCP OAuth HTTP flow", () => {
  it("registers a public client without a secret and rejects off-list redirects", async () => {
    const rejected = await post("register", { redirect_uris: ["https://off-list.example/cb"] });
    expect(rejected).toMatchObject({ status: "400 Bad Request", body: { error: "invalid_redirect_uri" } });
    expect(data.register).not.toHaveBeenCalled();
    const accepted = await post("register", { redirect_uris: [REDIRECT], token_endpoint_auth_method: "none" });
    expect(accepted).toMatchObject({ status: "201 Created", body: { client_id: data.client, token_endpoint_auth_method: "none" } });
    expect(accepted.body).not.toHaveProperty("client_secret");
  });

  it("requires S256, exact redirect and explicit consent for the registered audience", async () => {
    const missingPkce = params();
    missingPkce.delete("code_challenge");
    await expect(createAuthorization(missingPkce)).resolves.toMatchObject({ url: expect.stringContaining("error=invalid_request") });
    const badRedirect = params();
    badRedirect.set("redirect_uri", REDIRECT + "/");
    await expect(createAuthorization(badRedirect)).rejects.toThrow("does not match");
    const foreignProject = params();
    foreignProject.set("target_project_key", "foreign");
    await expect(createAuthorization(foreignProject)).resolves.toMatchObject({ url: expect.stringContaining("error=invalid_target") });
    const pending = await createAuthorization(params());
    if (pending.kind !== "consent") throw new Error(pending.url);
    expect((await getConsentInfo(pending.requestId))?.mcp).toEqual({
      projectKey: data.connector.projectKey, resource: data.connector.resource, permissions: data.connector.allowedPermissions,
    });
    await expect(approveAuthorization(pending.requestId, data.user, undefined, session())).rejects.toThrow("Select at least one");
    const badVerifier = codeRequest(await authorize());
    badVerifier.set("code_verifier", "y".repeat(43));
    expect((await post("token", badVerifier)).body.error).toBe("invalid_grant");
    const badResource = codeRequest(await authorize());
    badResource.set("resource", "https://foreign.example/mcp");
    expect((await post("token", badResource)).body.error).toBe("invalid_target");
    await issue();
  });

  it("binds the challenge to the device, consumes it once and revokes on refresh replay", async () => {
    const initial = await issue();
    expect(data.lockedRead).toHaveBeenCalledWith("share");
    expect([...data.tokens.keys()]).toEqual([tokenHash(initial.refresh_token, "refresh")]);
    expect(data.tokens.values().next().value?.expiresAt.getTime()).toBeGreaterThan(Date.now() + 2591999000);
    expect((await refresh(initial.refresh_token)).body).toMatchObject({
      error: "device_challenge_required", challenge_endpoint: expect.stringContaining("/oidc/mcp/refresh/challenge"),
    });
    const invalidDevice = await challenge(initial.refresh_token, "77777777-7777-4777-8777-777777777777");
    expect(invalidDevice.body.error).toBe("invalid_grant");
    const encrypted = await challenge(initial.refresh_token);
    expect(encrypted.body.expires_in).toBe(60);
    const proof = answer(encrypted.body);
    expect((await refresh(initial.refresh_token, { ...proof, challenge_response: "cernere-mcp-refresh:" + "z".repeat(43) })).body.error).toBe("invalid_grant");
    expect((await refresh(initial.refresh_token, proof)).body.error).toBe("invalid_grant");
    const rotated = await refresh(initial.refresh_token, answer((await challenge(initial.refresh_token)).body));
    expect(rotated.status).toBe("200 OK");
    expect(data.lockedRead).toHaveBeenCalledWith("update");
    expect(rotated.body.refresh_token).not.toBe(initial.refresh_token);
    const access = String(rotated.body.access_token);
    expect((await inspect(initial.access_token)).body).toEqual({ active: false });
    expect((await inspect(access)).body).toMatchObject({ active: true, cr_user_id: data.user, device_id: data.device });
    expect((await refresh(initial.refresh_token)).body.error).toBe("invalid_grant");
    expect((await inspect(access)).body).toEqual({ active: false });
    expect(data.redis.has("mcp:oauth:access:" + tokenHash(access, "access"))).toBe(false);
  });

  it("rejects expired or rotated device proofs and rolls back refresh if Redis cannot store access", async () => {
    const initial = await issue();
    let proof = answer((await challenge(initial.refresh_token)).body);
    const stored = data.redis.get("mcp:oauth:challenge:" + proof.challenge_id)!;
    stored.exp = Date.now() - 1;
    expect((await refresh(initial.refresh_token, proof)).body.error).toBe("invalid_grant");
    proof = answer((await challenge(initial.refresh_token)).body);
    const other = generateKeyPairSync("ec", { namedCurve: "prime256v1" });
    const original = data.publicKey;
    data.publicKey = other.publicKey.export({ format: "der", type: "spki" }).toString("base64url");
    expect((await refresh(initial.refresh_token, proof)).body.error).toBe("invalid_grant");
    data.publicKey = original;
    proof = answer((await challenge(initial.refresh_token)).body);
    data.writeAccessFails = true;
    expect((await refresh(initial.refresh_token, proof)).status).toBe("500 Internal Server Error");
    expect(data.grant?.accessTokenHash).toBe(tokenHash(initial.access_token, "access"));
    expect([...data.tokens.values()][0].usedAt).toBeNull();
    data.writeAccessFails = false;
    const retried = await refresh(initial.refresh_token, answer((await challenge(initial.refresh_token)).body));
    expect(retried.status).toBe("200 OK");
  });

  it("serializes concurrent refresh requests and invalidates the winning access on reuse", async () => {
    const initial = await issue();
    const first = answer((await challenge(initial.refresh_token)).body);
    const second = answer((await challenge(initial.refresh_token)).body);
    const responses = await Promise.all([refresh(initial.refresh_token, first), refresh(initial.refresh_token, second)]);
    const winner = responses.find((response) => response.status === "200 OK");
    expect(responses.filter((response) => response.status === "200 OK")).toHaveLength(1);
    expect(responses.find((response) => response !== winner)?.body.error).toBe("invalid_grant");
    expect((await inspect(String(winner?.body.access_token))).body).toEqual({ active: false });
  });

  it("allows a challenge-free connector to rotate until its policy requires device proof", async () => {
    data.connector.requireDeviceChallenge = false;
    const initial = await issue();
    const rotated = await refresh(initial.refresh_token);
    expect(rotated.status).toBe("200 OK");
    data.connector.requireDeviceChallenge = true;
    expect((await refresh(String(rotated.body.refresh_token))).body.error).toBe("device_challenge_required");
  });

  it("limits introspection to the authenticated project and revokes the family by access token", async () => {
    const initial = await issue();
    expect((await inspect(initial.access_token)).body).toMatchObject({ active: true, permissions: ["mcp:dashboard:read"] });
    expect((await inspect(initial.access_token, "foreign")).body).toEqual({ active: false });
    expect((await inspect(initial.access_token, "dashboard", data.connector.resource + "/")).body).toEqual({ active: false });
    expect((await inspect(initial.access_token, "dashboard", data.connector.resource, "wrong")).status).toBe("401 Unauthorized");
    data.connector.isActive = false;
    expect((await inspect(initial.access_token)).body).toEqual({ active: false });
    data.connector.isActive = true;
    data.userActive = false;
    expect((await inspect(initial.access_token)).body).toEqual({ active: false });
    data.userActive = true;
    data.readAccessFails = true;
    expect((await inspect(initial.access_token)).body).toEqual({ active: false });
    data.readAccessFails = false;
    expect((await post("revoke", { client_id: "other-client", token: initial.access_token })).status).toBe("200 OK");
    expect((await inspect(initial.access_token)).body.active).toBe(true);
    expect((await post("revoke", { client_id: data.client, token: initial.access_token })).status).toBe("200 OK");
    expect((await inspect(initial.access_token)).body).toEqual({ active: false });
    expect((await refresh(initial.refresh_token)).body.error).toBe("invalid_grant");
  });
});

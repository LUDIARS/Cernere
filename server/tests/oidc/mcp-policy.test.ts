import { generateKeyPairSync } from "node:crypto";
import { describe, expect, it } from "vitest";
import { allowedDcrRedirect, effectiveMcpPermissions, isMcpResource, matchesMcpAudience } from "../../src/mcp-oauth/policy.js";
import { decryptMcpRefreshChallenge, encryptMcpRefreshChallenge } from "../../src/mcp-oauth/challenge-crypto.js";
import { dcrAllowedHosts } from "../../src/mcp-oauth/registration.js";

describe("MCP OAuth policy", () => {
  it("matches raw registered hosts and rejects URI aliases, fragments and user info", () => {
    const hosts = dcrAllowedHosts(undefined, "https://frontend.example", "https://issuer.example");
    for (const uri of ["https://claude.ai/cb", "https://CHATGPT.COM/cb", "http://127.0.0.1:8372/cb",
      "http://localhost/cb?x=1", "https://frontend.example/cb", "https://issuer.example/cb"]) {
      expect(allowedDcrRedirect(uri, hosts)).toBe(true);
    }
    for (const uri of ["https://claude.ai.evil.test/cb", "https://claude.ai@evil.test/cb", "https://@claude.ai/cb",
      "https://claude.ai/cb#", "https://claude.ai\\@example.test/cb", "http://claude.ai/cb", "http://127.1/cb",
      "http://2130706433/cb", "https://%63laude.ai/cb", "https:///claude.ai/cb", " https://claude.ai/cb"]) {
      expect(allowedDcrRedirect(uri, hosts)).toBe(false);
    }
    expect(allowedDcrRedirect("https://claude.ai/cb", dcrAllowedHosts(" other.test "))).toBe(false);
    expect(allowedDcrRedirect("https://other.test/cb", dcrAllowedHosts(" other.test "))).toBe(true);
  });

  it("intersects the exact permission keys and the exact project/resource audience", () => {
    const read = "mcp:dashboard:read";
    const edit = "mcp:dashboard:write";
    const exportEvents = "mcp:events:export";
    expect(effectiveMcpPermissions([read, read, edit], [read, edit, exportEvents], [read, exportEvents])).toEqual([read]);
    expect(effectiveMcpPermissions([edit], [read], [edit])).toEqual([]);
    const grant = { projectKey: "service", resource: "https://service.example/mcp" };
    expect(isMcpResource(grant.resource)).toBe(true);
    expect(isMcpResource(grant.resource + "#")).toBe(false);
    expect(matchesMcpAudience(grant, "service")).toBe(true);
    expect(matchesMcpAudience(grant, "service", grant.resource)).toBe(true);
    expect(matchesMcpAudience(grant, "service", grant.resource + "/")).toBe(false);
    expect(matchesMcpAudience(grant, "other", grant.resource)).toBe(false);
  });
});

describe("MCP refresh challenge wire format", () => {
  it("decrypts using the device key and authenticates every binding", () => {
    const device = generateKeyPairSync("ec", { namedCurve: "prime256v1" });
    const other = generateKeyPairSync("ec", { namedCurve: "prime256v1" });
    const deviceKey = device.publicKey.export({ format: "der", type: "spki" }).toString("base64url");
    const plaintext = "cernere-mcp-refresh:challenge";
    const sealed = encryptMcpRefreshChallenge(plaintext, "challenge-id", "device-id", "client-id", deviceKey);
    expect(Buffer.from(sealed.iv, "base64url")).toHaveLength(12);
    expect(Buffer.from(sealed.auth_tag, "base64url")).toHaveLength(16);
    expect(decryptMcpRefreshChallenge(sealed, "client-id", device.privateKey)).toBe(plaintext);
    expect(() => decryptMcpRefreshChallenge(sealed, "client-id", other.privateKey)).toThrow();
    expect(() => decryptMcpRefreshChallenge(sealed, "different-client", device.privateKey)).toThrow();
    expect(() => decryptMcpRefreshChallenge({ ...sealed, device_id: "different-device" }, "client-id", device.privateKey)).toThrow();
    expect(() => decryptMcpRefreshChallenge({ ...sealed, challenge_id: "different-id" }, "client-id", device.privateKey)).toThrow();
    const bytes = Buffer.from(sealed.ciphertext, "base64url");
    bytes[0] ^= 1;
    expect(() => decryptMcpRefreshChallenge({ ...sealed, ciphertext: bytes.toString("base64url") }, "client-id", device.privateKey)).toThrow();
  });
});

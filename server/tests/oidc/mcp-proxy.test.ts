import { describe, expect, it } from "vitest";
import { isBackendPath } from "../../../frontend/serve/backend-proxy.mjs";

describe("MCP OAuth frontend proxy", () => {
  it("forwards OAuth metadata and protocol endpoints while serving the consent route in the SPA", () => {
    for (const path of ["/.well-known/oauth-authorization-server", "/oidc/authorize", "/oidc/token",
      "/oidc/register", "/oidc/introspect", "/oidc/revoke", "/oidc/mcp/refresh/challenge"]) {
      expect(isBackendPath(path)).toBe(true);
    }
    expect(isBackendPath("/oidc/consent")).toBe(false);
    expect(isBackendPath("/oidc/token/extra")).toBe(false);
  });
});

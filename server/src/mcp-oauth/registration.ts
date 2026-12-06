import { z } from "zod";
import { config } from "../config.js";
import { registerClient } from "../oidc/clients.js";
import { OidcError } from "../oidc/error.js";
import { allowedDcrRedirect } from "./policy.js";

const MCP_GRANT_TYPES = ["authorization_code", "refresh_token"] as const;
const registrationSchema = z.object({
  client_name: z.string().trim().min(1).max(120).default("MCP client"),
  token_endpoint_auth_method: z.enum(["none", "client_secret_basic", "client_secret_post"]).default("client_secret_basic"),
  grant_types: z.array(z.enum(MCP_GRANT_TYPES)).min(1).max(2).default([...MCP_GRANT_TYPES]),
  response_types: z.tuple([z.literal("code")]).default(["code"]),
});

export function dcrAllowedHosts(configured: string | undefined, ...publicUrls: string[]): ReadonlySet<string> {
  if (configured !== undefined) return new Set(configured.split(",").map((host) => host.trim().toLowerCase()).filter(Boolean));
  const hosts = new Set(["claude.ai", "chatgpt.com", "localhost", "127.0.0.1"]);
  for (const url of publicUrls) if (URL.canParse(url)) hosts.add(new URL(url).hostname);
  return hosts;
}

export async function registerMcpClient(input: Record<string, unknown>): Promise<Record<string, unknown>> {
  const hosts = dcrAllowedHosts(config.mcpDcrAllowedHosts, config.frontendUrl, config.publicUrl);
  const redirects = z.array(z.string().max(2048)).min(1).max(10).safeParse(input.redirect_uris);
  if (!redirects.success || !redirects.data.every((uri) => allowedDcrRedirect(uri, hosts))) {
    throw new OidcError("invalid_redirect_uri", "Every redirect_uri must match the configured host and transport policy");
  }
  const metadata = registrationSchema.safeParse(input);
  if (!metadata.success || !metadata.data.grant_types.includes("authorization_code")) {
    throw new OidcError("invalid_client_metadata", "MCP clients must support the authorization code grant and code response type");
  }
  const { client_name, token_endpoint_auth_method, response_types } = metadata.data;
  const { client, clientSecret } = await registerClient({ name: client_name, redirectUris: redirects.data },
    null, { mcpOnly: true, tokenEndpointAuthMethod: token_endpoint_auth_method });
  return {
    client_id: client.clientId,
    client_id_issued_at: Math.floor(Date.parse(client.createdAt) / 1000),
    ...(clientSecret ? { client_secret: clientSecret, client_secret_expires_at: 0 } : {}),
    client_name,
    redirect_uris: client.redirectUris,
    token_endpoint_auth_method,
    response_types,
    grant_types: [...MCP_GRANT_TYPES],
  };
}

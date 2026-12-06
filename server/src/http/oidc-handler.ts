/**
 * OIDC Provider HTTP ハンドラ (uWebSockets.js)
 *
 * 外部 RP 向け (public, CORS *):
 *   GET  /.well-known/openid-configuration   discovery
 *   GET  /.well-known/jwks.json              署名公開鍵
 *   GET  /oidc/authorize                     認可 → consent へ redirect
 *   POST /oidc/token                         code → id_token + access_token
 *   GET  /oidc/userinfo                      access_token → claims
 *
 * フロント (consent 仲介、 CORS = frontendUrl + credentials):
 *   GET  /api/auth/oidc/request?request_id=  consent 表示用の情報
 *   POST /api/auth/oidc/approve              { request_id } + Bearer user token
 *   POST /api/auth/oidc/deny                 { request_id }
 */

import type uWS from "uWebSockets.js";
import { config } from "../config.js";
import { AppError } from "../error.js";
import { verifyToken, extractBearerToken } from "../auth/jwt.js";
import { isOidcEnabled, getOidcJwks } from "../auth/oidc-keys.js";
import { devLog, devError } from "../logging/dev-logger.js";
import { checkRateLimit } from "../redis.js";
import { registerMcpClient } from "../mcp-oauth/registration.js";
import { createMcpRefreshChallenge } from "../mcp-oauth/refresh-challenge.js";
import { introspectMcpToken, revokeMcpToken } from "../mcp-oauth/token-endpoints.js";
import { MCP_CHALLENGE_PATH } from "../mcp-oauth/policy.js";
import { resolveClientIp } from "./client-ip.js";
import { rateLimitSubject } from "./rate-limit-subject.js";
import {
  OidcError,
  createAuthorization,
  approveAuthorization,
  denyAuthorization,
  getConsentInfo,
  exchangeToken,
  authenticateClient,
  userinfo,
  discoveryDocument,
  type TokenRequestParams,
} from "../oidc/provider.js";

// ── uWS ヘルパー ────────────────────────────────────────────

function readBody(res: uWS.HttpResponse, onAbort: () => void): Promise<string> {
  return new Promise((resolve, reject) => {
    const chunks: Buffer[] = [];
    let length = 0;
    let failed = false;
    res.onData((chunk, isLast) => {
      if (failed) return;
      length += chunk.byteLength;
      if (length > 32768) { failed = true; chunks.length = 0; reject(AppError.badRequest("Request body too large")); return; }
      chunks.push(Buffer.from(new Uint8Array(chunk)));
      if (isLast) resolve(Buffer.concat(chunks).toString("utf8"));
    });
    res.onAborted(() => { onAbort(); chunks.length = 0; reject(new Error("Request aborted")); });
  });
}

function json(res: uWS.HttpResponse, status: string, data: unknown, origin = "*", credentials = false, authenticate = false): void {
  res.cork(() => {
    res.writeStatus(status)
      .writeHeader("Content-Type", "application/json")
      .writeHeader("Access-Control-Allow-Origin", origin);
    if (credentials) res.writeHeader("Access-Control-Allow-Credentials", "true");
    if (authenticate) res.writeHeader("WWW-Authenticate", 'Basic realm="Cernere"');
    res.writeHeader("Cache-Control", "no-store");
    res.end(JSON.stringify(data));
  });
}

function redirect(res: uWS.HttpResponse, url: string): void {
  res.cork(() => {
    res.writeStatus("302 Found").writeHeader("Location", url).writeHeader("Cache-Control", "no-store").end();
  });
}

function htmlError(res: uWS.HttpResponse, status: string, message: string): void {
  res.cork(() => {
    res.writeStatus(status).writeHeader("Content-Type", "text/html; charset=utf-8").end(
      `<!doctype html><meta charset="utf-8"><title>Authorization error</title>` +
      `<body style="font-family:system-ui;padding:2rem"><h1>Authorization error</h1>` +
      `<p>${escapeHtml(message)}</p></body>`,
    );
  });
}

function escapeHtml(s: string): string {
  return s.replace(/[&<>"']/g, (c) =>
    ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c] ?? c));
}

function disabledGuard(res: uWS.HttpResponse): boolean {
  if (isOidcEnabled()) return false;
  json(res, "503 Service Unavailable", { error: "oidc_disabled", error_description: "OIDC provider is not configured" });
  return true;
}

// ── discovery / jwks ────────────────────────────────────────

export function handleOidcDiscovery(res: uWS.HttpResponse): void {
  if (disabledGuard(res)) return;
  res.cork(() => {
    res.writeStatus("200 OK")
      .writeHeader("Content-Type", "application/json")
      .writeHeader("Access-Control-Allow-Origin", "*")
      .writeHeader("Cache-Control", "public, max-age=300")
      .end(JSON.stringify(discoveryDocument()));
  });
}

export function handleOidcJwks(res: uWS.HttpResponse): void {
  if (disabledGuard(res)) return;
  res.cork(() => {
    res.writeStatus("200 OK")
      .writeHeader("Content-Type", "application/json")
      .writeHeader("Access-Control-Allow-Origin", "*")
      .writeHeader("Cache-Control", "public, max-age=300")
      .end(JSON.stringify(getOidcJwks()));
  });
}

// ── authorize ───────────────────────────────────────────────

export function handleOidcAuthorize(res: uWS.HttpResponse, req: uWS.HttpRequest): void {
  if (disabledGuard(res)) return;
  const query = req.getQuery() ?? "";
  let aborted = false;
  res.onAborted(() => { aborted = true; });

  (async () => {
    try {
      const outcome = await createAuthorization(new URLSearchParams(query));
      if (aborted) return;
      if (outcome.kind === "redirect") {
        redirect(res, outcome.url);
        return;
      }
      // consent 画面へ。 フロントが request_id を読んで承認/拒否する。
      redirect(res, `${config.frontendUrl}/oidc/consent?request_id=${encodeURIComponent(outcome.requestId)}`);
    } catch (err) {
      if (aborted) return;
      const msg = err instanceof Error ? err.message : "invalid request";
      devLog("oidc.authorize.error", { msg });
      htmlError(res, "400 Bad Request", msg);
    }
  })();
}

// ── token ───────────────────────────────────────────────────

function readOAuthFields(body: string, contentType: string): Record<string, unknown> {
  if (!contentType.includes("application/json")) {
    const values = new URLSearchParams(body);
    for (const key of values.keys()) {
      if (values.getAll(key).length > 1) throw new OidcError("invalid_request", "Repeated OAuth parameter");
    }
    return Object.fromEntries(values);
  }
  try {
    const value: unknown = JSON.parse(body);
    if (value && typeof value === "object" && !Array.isArray(value)) return value as Record<string, unknown>;
  } catch { /* Invalid JSON and non-object inputs share the OAuth error below. */ }
  throw new OidcError("invalid_request", "Expected a JSON object");
}

function textField(fields: Record<string, unknown>, key: string): string | undefined {
  const value = fields[key];
  if (value === undefined || typeof value === "string") return value;
  throw new OidcError("invalid_request", key + " must be a string");
}

function clientParams(fields: Record<string, unknown>, authHeader: string): TokenRequestParams {
  const clientId = textField(fields, "client_id");
  const clientSecret = textField(fields, "client_secret");
  if (!authHeader) return { clientId, clientSecret, clientAuthMethod: clientSecret === undefined ? undefined : "client_secret_post" };
  if (!/^Basic [A-Za-z0-9+/]+={0,2}$/i.test(authHeader) || clientSecret !== undefined) {
    throw new OidcError("invalid_client", "Invalid client authentication", 401);
  }
  try {
    const decoded = Buffer.from(authHeader.slice(6), "base64").toString("utf8");
    const separator = decoded.indexOf(":");
    if (separator > 0) {
      const id = decodeURIComponent(decoded.slice(0, separator));
      if (clientId === undefined || clientId === id) {
        return { clientId: id, clientSecret: decodeURIComponent(decoded.slice(separator + 1)), clientAuthMethod: "client_secret_basic" };
      }
    }
  } catch { /* A malformed OAuth-encoded credential is invalid. */ }
  throw new OidcError("invalid_client", "Invalid client authentication", 401);
}

function parseTokenBody(body: string, contentType: string, authHeader: string): TokenRequestParams {
  const fields = readOAuthFields(body, contentType);
  return {
    ...clientParams(fields, authHeader),
    grantType: textField(fields, "grant_type"),
    code: textField(fields, "code"),
    redirectUri: textField(fields, "redirect_uri"),
    codeVerifier: textField(fields, "code_verifier"),
    refreshToken: textField(fields, "refresh_token"),
    resource: textField(fields, "resource"),
    deviceId: textField(fields, "device_id"),
    challengeId: textField(fields, "challenge_id"),
    challengeResponse: textField(fields, "challenge_response"),
  };
}

function oauthError(res: uWS.HttpResponse, err: OidcError): void {
  json(res, statusLine(err.httpStatus), {
    error: err.error,
    error_description: err.description,
    ...(err.error === "device_challenge_required" ? { challenge_endpoint: config.oidcIssuer + MCP_CHALLENGE_PATH } : {}),
  }, "*", false, err.httpStatus === 401);
}

export function handleOidcToken(res: uWS.HttpResponse, req: uWS.HttpRequest): void {
  if (disabledGuard(res)) return;
  const contentType = req.getHeader("content-type") ?? "";
  const authHeader = req.getHeader("authorization") ?? "";
  let aborted = false;
  res.onAborted(() => { aborted = true; });

  (async () => {
    try {
      const body = await readBody(res, () => { aborted = true; });
      if (aborted) return;
      const params = parseTokenBody(body, contentType, authHeader);
      const result = await exchangeToken(params);
      if (aborted) return;
      json(res, "200 OK", result);
    } catch (err) {
      if (aborted) return;
      if (err instanceof OidcError) {
        oauthError(res, err);
      } else if (err instanceof AppError && err.statusCode === 400) {
        oauthError(res, new OidcError("invalid_request", err.message));
      } else {
        devLog("oidc.token.500", { type: err instanceof Error ? err.name : typeof err });
        json(res, "500 Internal Server Error", { error: "server_error", error_description: "internal error" });
      }
    }
  })();
}

type McpPost = "register" | "challenge" | "introspect" | "revoke";

export function handleMcpOidcPost(action: McpPost, res: uWS.HttpResponse, req: uWS.HttpRequest): void {
  if (disabledGuard(res)) return;
  const contentType = req.getHeader("content-type");
  const authHeader = req.getHeader("authorization");
  const ip = resolveClientIp(Buffer.from(res.getRemoteAddressAsText()).toString(),
    req.getHeader("cf-connecting-ip"), config.trustedProxies);
  let aborted = false;
  (async () => {
    try {
      const body = await readBody(res, () => { aborted = true; });
      if (aborted) return;
      const fields = readOAuthFields(body, contentType);
      if (action === "register" || action === "challenge") {
        try {
          await checkRateLimit("mcp-oauth:" + action + ":" + rateLimitSubject(ip), action === "register" ? 20 : 120, 60);
        } catch (err) {
          if (err instanceof Error && err.message.startsWith("Rate limit exceeded.")) {
            throw new OidcError("slow_down", "Too many requests", 429);
          }
          throw err;
        }
      }
      let result: unknown;
      switch (action) {
        case "register":
          result = await registerMcpClient(fields);
          break;
        case "challenge":
          result = await createMcpRefreshChallenge(fields);
          break;
        case "introspect":
          result = await introspectMcpToken({
            ...clientParams(fields, authHeader), token: textField(fields, "token"), resource: textField(fields, "resource"),
          });
          break;
        case "revoke": {
          const client = await authenticateClient(clientParams(fields, authHeader));
          await revokeMcpToken(client.clientId, textField(fields, "token"));
          break;
        }
      }
      if (aborted) return;
      if (action === "revoke") res.cork(() => res.writeStatus("200 OK").writeHeader("Cache-Control", "no-store")
        .writeHeader("Access-Control-Allow-Origin", "*").end());
      else json(res, action === "register" ? "201 Created" : "200 OK", result);
    } catch (err) {
      if (aborted) return;
      if (err instanceof OidcError) oauthError(res, err);
      else if (err instanceof AppError && err.statusCode === 400) oauthError(res, new OidcError("invalid_request", err.message));
      else {
        devLog("mcp.oauth.request_failed", { action, type: err instanceof Error ? err.name : typeof err });
        if (action === "introspect") json(res, "200 OK", { active: false });
        else oauthError(res, new OidcError("server_error", "MCP authorization is temporarily unavailable", 503));
      }
    }
  })();
}

// ── userinfo ────────────────────────────────────────────────

export function handleOidcUserinfo(res: uWS.HttpResponse, req: uWS.HttpRequest): void {
  if (disabledGuard(res)) return;
  const authHeader = req.getHeader("authorization") ?? "";
  let aborted = false;
  res.onAborted(() => { aborted = true; });

  (async () => {
    try {
      const token = extractBearerToken(authHeader);
      const claims = await userinfo(token);
      if (aborted) return;
      json(res, "200 OK", claims);
    } catch (err) {
      if (aborted) return;
      // RFC 6750: 401 + WWW-Authenticate
      res.cork(() => {
        res.writeStatus("401 Unauthorized")
          .writeHeader("WWW-Authenticate", 'Bearer error="invalid_token"')
          .writeHeader("Content-Type", "application/json")
          .writeHeader("Access-Control-Allow-Origin", "*")
          .end(JSON.stringify({ error: "invalid_token", error_description: "Token is invalid or authorization changed" }));
      });
    }
  })();
}

// ── consent (frontend) ──────────────────────────────────────

export function handleOidcConsentInfo(res: uWS.HttpResponse, req: uWS.HttpRequest): void {
  if (disabledGuard(res)) return;
  const query = new URLSearchParams(req.getQuery() ?? "");
  const requestId = query.get("request_id") ?? "";
  const token = extractBearerToken(req.getHeader("authorization") ?? "");
  let aborted = false;
  res.onAborted(() => { aborted = true; });

  (async () => {
    try {
      const info = await getConsentInfo(requestId, token ? await verifyToken(token) : undefined);
      if (aborted) return;
      if (!info) {
        json(res, "404 Not Found", { error: "Invalid or expired authorization request" }, config.frontendUrl, true);
        return;
      }
      json(res, "200 OK", info, config.frontendUrl, true);
    } catch (err) {
      if (aborted) return;
      json(res, "500 Internal Server Error", { error: (err as Error).message }, config.frontendUrl, true);
    }
  })();
}

export function handleOidcApprove(res: uWS.HttpResponse, req: uWS.HttpRequest): void {
  if (disabledGuard(res)) return;
  const authHeader = req.getHeader("authorization") ?? "";
  let aborted = false;
  res.onAborted(() => { aborted = true; });

  (async () => {
    try {
      const token = extractBearerToken(authHeader);
      if (!token) throw AppError.unauthorized("No token provided");
      const body = await readBody(res, () => { aborted = true; });
      if (aborted) return;
      const claims = await verifyToken(token);
      const parsed = parseJson(body);
      const requestId = (parsed.request_id as string | undefined) ?? "";
      if (!requestId) throw AppError.badRequest("request_id is required");
      // 同意画面で許可した推奨 (consent_mode warn/enforce の RP)。省略は保存済みの同意で進める。
      const recommended = parsed.recommended;
      if (recommended !== undefined && (!Array.isArray(recommended) || recommended.some((k) => typeof k !== "string"))) {
        throw AppError.badRequest("recommended must be an array of permission keys");
      }
      const mcpPermissions = parsed.mcp_permissions;
      if (mcpPermissions !== undefined && (!Array.isArray(mcpPermissions) || mcpPermissions.some((k) => typeof k !== "string"))) {
        throw AppError.badRequest("mcp_permissions must be an array of permission keys");
      }

      const result = await approveAuthorization(requestId, claims.sub, claims.authentication, claims,
        recommended as string[] | undefined, mcpPermissions as string[] | undefined);
      if (aborted) return;
      json(res, "200 OK", result, config.frontendUrl, true);
    } catch (err) {
      if (aborted) return;
      const status = err instanceof AppError ? statusLine(err.statusCode) : "400 Bad Request";
      // consent_required (同意画面で選ばずに承認した) を画面が見分けられるよう code を添える。
      const code = err instanceof AppError && err.code ? { code: err.code } : {};
      json(res, status, { error: (err as Error).message, ...code }, config.frontendUrl, true);
    }
  })();
}

export function handleOidcDeny(res: uWS.HttpResponse, req: uWS.HttpRequest): void {
  if (disabledGuard(res)) return;
  let aborted = false;
  res.onAborted(() => { aborted = true; });

  (async () => {
    try {
      const body = await readBody(res, () => { aborted = true; });
      if (aborted) return;
      const requestId = (parseJson(body).request_id as string | undefined) ?? "";
      if (!requestId) throw AppError.badRequest("request_id is required");
      const result = await denyAuthorization(requestId);
      if (aborted) return;
      json(res, "200 OK", result, config.frontendUrl, true);
    } catch (err) {
      if (aborted) return;
      const status = err instanceof AppError ? statusLine(err.statusCode) : "400 Bad Request";
      json(res, status, { error: (err as Error).message }, config.frontendUrl, true);
    }
  })();
}

// ── misc ────────────────────────────────────────────────────

function parseJson(body: string): Record<string, unknown> {
  if (!body) return {};
  try { return JSON.parse(body) as Record<string, unknown>; } catch { return {}; }
}

function statusLine(code: number): string {
  const map: Record<number, string> = {
    400: "400 Bad Request",
    401: "401 Unauthorized",
    403: "403 Forbidden",
    404: "404 Not Found",
    429: "429 Too Many Requests",
    500: "500 Internal Server Error",
    503: "503 Service Unavailable",
  };
  return map[code] ?? `${code} Error`;
}

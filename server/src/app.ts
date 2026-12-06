/**
 * Cernere Server — uWebSockets.js アプリケーション
 *
 * WS メインの認証プラットフォーム。HTTP は OAuth コールバックと
 * 認証 REST の最小セットのみ。
 */

import uWS from "uWebSockets.js";
import { config } from "./config.js";
import { handleAuthRoute } from "./http/auth-handler.js";
import { registerMfaRoutes } from "./http/mfa-routes.js";
import { registerOnsiteRoutes } from "./http/onsite-routes.js";
import { registerVenueRegistrationRoutes } from "./http/venue-registration-routes.js";
import { registerVobRoutes } from "./http/vob-routes.js";
import { registerGlabGithubRoutes } from "./http/glab-github-routes.js";
import { registerWorkloadRoutes } from './http/workload-routes.js';
import { handlePasskeyRoute } from "./http/passkey-handler.js";
import { handleDeviceRoute } from "./http/device-handler.js";
import { handleFaceConsentRoute } from "./http/face-consent-handler.js";
import { handleConsentRoute } from "./http/consent-handler.js";
import { handleFaceRevocationRoute } from "./http/face-revocation-handler.js";
import { handleIdentityRosterRoute } from "./http/identity-roster-handler.js";
import { handleActionAuthRoute } from "./http/action-auth-handler.js";
import { handleFederationRoute } from "./http/federation-handler.js";
import { handleAuthCodeExchange } from "./http/auth-code-exchange-handler.js";
import { handleCompositeServiceRoute } from "./http/composite-service-handler.js";
import { exportProjectSchemas } from "./http/project-schema-handler.js";
import { getPublicKeys } from "./auth/paseto.js";
import { handleCompositeRoute } from "./http/composite-handler.js";
import { compositeAllowedOrigins } from "./auth/composite-redirect.js";
import { handleOAuthRoute } from "./http/oauth-handler.js";
import {
  handleOidcDiscovery,
  handleOidcJwks,
  handleOidcAuthorize,
  handleOidcToken,
  handleOidcUserinfo,
  handleOidcConsentInfo,
  handleOidcApprove,
  handleOidcDeny,
  handleMcpOidcPost,
} from "./http/oidc-handler.js";
import { MCP_CHALLENGE_PATH } from "./mcp-oauth/policy.js";
import { devLog, devError } from "./logging/dev-logger.js";
import { AppError } from "./error.js";
import {
  handleWsOpen,
  handleWsMessage,
  handleWsClose,
} from "./ws/handler.js";
import { resolveWsAuth } from "./ws/auth.js";
import { guestSlots } from "./ws/guest-limits.js";
import {
  handleProjectWsOpen,
  handleProjectWsMessage,
  handleProjectWsClose,
  resolveProjectWsAuth,
  type ProjectWsUserData,
} from "./ws/project-handler.js";
import {
  handleCompositeAuthOpen,
  handleCompositeAuthMessage,
  handleCompositeAuthClose,
  resolveCompositeTicket,
  type CompositeWsUserData,
} from "./ws/composite-auth.js";
import { logProjectWsRejected } from "./logging/auth-logger.js";
import { resolveClientIp } from "./http/client-ip.js";

// ── uWS UserData (WS 接続ごとに保持) ──────────────────────

export interface WsUserData {
  userId: string;
  sessionId: string;
  isGuest: boolean;
  promoted: boolean;
  /** upgrade 時の接続元 IP (ゲストログインの per-IP レート制限に使う。監査用途)。 */
  ip?: string;
  /** ゲスト枠を取った接続元 (ws/guest-limits.ts)。閉じるか昇格したときに返して消す。 */
  guestSlot?: string;
  /**
   * close 後に send() するレースを防ぐフラグ。close ハンドラで即 true にする。
   * uWS は閉じた WebSocket を触ると例外を投げるため、async の await 挟み後の
   * send は必ず closed チェックが必要。
   */
  closed: boolean;
}

// ── HTTP ヘルパー ──────────────────────────────────────────

/** 接続元 IP。 信頼するプロキシ経由のときだけ CF-Connecting-IP を採る (http/client-ip.ts)。
 *  uWS の req は await の前にしか読めないので、 ハンドラの先頭で呼ぶこと。 */
function getRemoteIp(res: uWS.HttpResponse, req: uWS.HttpRequest, requireForwardedIp = false): string | undefined {
  let peer: string | undefined;
  try {
    peer = Buffer.from(res.getRemoteAddressAsText()).toString() || undefined;
  } catch {
    peer = undefined;
  }
  return resolveClientIp(peer, req.getHeader("cf-connecting-ip") || undefined, config.trustedProxies, requireForwardedIp);
}

/**
 * WS 認証情報を Sec-WebSocket-Protocol 経由で受け取る。
 *
 * URL クエリ (`?token=...`) は reverse proxy / アクセスログ / ブラウザ履歴に
 * 平文で残るため、 credential は subprotocol に載せるのが安全。 クライアントは
 *   Sec-WebSocket-Protocol: bearer, <jwt>
 *   Sec-WebSocket-Protocol: session, <session_id>
 *   Sec-WebSocket-Protocol: ticket, <ticket>
 * のように「スキーム, 値」のペアを並べる。 サーバは認識したスキーム名 (値では
 * ない) だけを echo して upgrade する (echo は必ずクライアント提示リスト内の
 * 単一 subprotocol でなければならない)。
 *
 * 後方互換: 当面は URL クエリも fallback として受理する (呼び出し側で query を
 * OR する)。 全クライアント (frontend + 各 service) 移行後に query 受理を撤去する。
 */
function parseWsAuthProtocol(
  protoHeader: string | undefined,
): { creds: Map<string, string>; echo?: string } {
  const creds = new Map<string, string>();
  let echo: string | undefined;
  if (!protoHeader) return { creds };
  const parts = protoHeader.split(",").map((s) => s.trim()).filter(Boolean);
  const known = new Set(["bearer", "session", "ticket"]);
  for (let i = 0; i < parts.length - 1; i++) {
    const scheme = parts[i];
    const value = parts[i + 1];
    if (known.has(scheme) && value && !creds.has(scheme)) {
      creds.set(scheme, value);
      if (!echo) echo = scheme; // 最初に認識したスキーム名を echo する
    }
  }
  return { creds, echo };
}

/**
 * 上限を明示しない route の本文上限。 認証 API の JSON は数 KB で足りる。
 * 無制限だと未認証の大きな POST を数本並べるだけでメモリを使い切れる (外部公開時の DoS)。
 */
export const DEFAULT_MAX_BODY_BYTES = 256 * 1024;

function readBodyBuffer(
  res: uWS.HttpResponse,
  maxBytes = DEFAULT_MAX_BODY_BYTES,
  onAborted?: () => void,
): Promise<Buffer> {
  return new Promise((resolve, reject) => {
    const chunks: Buffer[] = [];
    let totalBytes = 0;
    let settled = false;
    res.onData((chunk, isLast) => {
      if (settled) return;
      // uWS の ArrayBuffer は callback 後に再利用されるため、必ず所有コピーを取る。
      const bytes = Buffer.from(new Uint8Array(chunk));
      totalBytes += bytes.length;
      if (totalBytes > maxBytes) {
        settled = true;
        chunks.length = 0;
        reject(AppError.badRequest("Request body is too large"));
        return;
      }
      chunks.push(bytes);
      if (!isLast) return;
      settled = true;
      resolve(Buffer.concat(chunks, totalBytes));
    });
    res.onAborted(() => {
      onAborted?.();
      if (settled) return;
      settled = true;
      reject(new Error("Request aborted"));
    });
  });
}

function readBody(
  res: uWS.HttpResponse,
  maxBytes = DEFAULT_MAX_BODY_BYTES,
  onAborted?: () => void,
): Promise<string> {
  // Buffer として結合してから UTF-8 decode し、chunk 境界での文字化けを防ぐ。
  return readBodyBuffer(res, maxBytes, onAborted).then((body) => body.toString("utf8"));
}

const NO_STORE_HEADERS = { "Cache-Control": "no-store" } as const;

function jsonResponse(
  res: uWS.HttpResponse,
  status: string,
  data: unknown,
  cookies: string[] = [],
  headers: Readonly<Record<string, string>> = {},
): void {
  try {
    res.cork(() => {
      res.writeStatus(status)
        .writeHeader("Content-Type", "application/json")
        .writeHeader("Access-Control-Allow-Origin", config.frontendUrl)
        .writeHeader("Access-Control-Allow-Credentials", "true");
      for (const [name, value] of Object.entries(headers)) res.writeHeader(name, value);
      for (const cookie of cookies) res.writeHeader("Set-Cookie", cookie);
      res.end(JSON.stringify(data));
    });
  } catch (err) {
    // 利用者が途中で切った応答に書くと uWS は例外を投げる。ハンドラの外へ漏れると
    // unhandledRejection でプロセスごと落ちるので、ここで止める (書く先はもう無い)。
    devLog("http.response.dropped", { status, reason: err instanceof Error ? err.message : String(err) });
  }
}

/**
 * Host ヘッダからホスト名を取る。壊れた値 (`[` や空) は 400。
 * try の外で new URL を作るとハンドラの Promise が reject され、プロセスが落ちる。
 */
function requestHostname(host: string): string {
  try {
    const hostname = new URL("https://" + host).hostname;
    if (hostname) return hostname;
  } catch { /* 下で 400 にする */ }
  throw AppError.badRequest("Invalid Host header");
}

/**
 * 認証ハンドラの throw を HTTP ステータスにマップする。
 * 既知の業務エラー (Unauthorized / not found / Rate limit / required) は
 * 4xx に、それ以外は 500 として扱う (サーバー側の不具合をクライアントに
 * 200/400 で隠蔽しないため)。
 */
const STATUS_TEXT: Record<number, string> = {
  400: "400 Bad Request",
  401: "401 Unauthorized",
  403: "403 Forbidden",
  404: "404 Not Found",
  409: "409 Conflict",
  422: "422 Unprocessable Entity",
  429: "429 Too Many Requests",
  500: "500 Internal Server Error",
  503: "503 Service Unavailable",
};

/** drizzle のクエリ失敗 (DrizzleQueryError) か、pg の SQLSTATE を持つ例外か。 */
export function isDatabaseError(err: unknown): boolean {
  if (!(err instanceof Error)) return false;
  if (err.name === "DrizzleQueryError" || err.message.startsWith("Failed query")) return true;
  const sqlState = (value: unknown) =>
    typeof (value as { code?: unknown })?.code === "string" && /^[0-9A-Z]{5}$/.test((value as { code: string }).code);
  return sqlState(err) || sqlState((err as { cause?: unknown }).cause);
}

export function classifyError(err: unknown): { status: string; message: string; code?: string } {
  // AppError は statusCode を明示的に持つため、メッセージ文言の正規表現マッチに
  // 依存せずそのまま使う。 メッセージがどんな文言でも (例: "Invalid or expired
  // token" のように "Unauthorized" を含まない) 正しい 4xx にマップされる。
  if (err instanceof AppError) {
    const status = STATUS_TEXT[err.statusCode] ?? "500 Internal Server Error";
    const message = err.statusCode >= 500 && !config.isDevelopment ? "Internal server error" : err.message;
    // code は機械可読な分岐用 (§11.4)。 持たない AppError では undefined のまま。
    return err.code ? { status, message, code: err.code } : { status, message };
  }

  // DB の例外は文言に SQL 文と params (= 利用者の入力) を含む。下の文言判定に掛けると、入力に
  // "Unauthorized" 等を混ぜるだけで 4xx として SQL 文が返ってしまうので、常に 500 + 固定文言にする。
  if (isDatabaseError(err)) {
    return { status: "500 Internal Server Error", message: "Internal server error" };
  }

  const msg = err instanceof Error ? err.message : String(err ?? "Internal error");

  if (/Unauthorized/i.test(msg)) return { status: "401 Unauthorized", message: msg };
  if (/Forbidden/i.test(msg)) return { status: "403 Forbidden", message: msg };
  if (/not found/i.test(msg)) return { status: "404 Not Found", message: msg };
  if (/Rate limit/i.test(msg)) return { status: "429 Too Many Requests", message: msg };

  // 入力検証で投げる典型的な業務エラー
  if (
    /required/i.test(msg)
    || /must be at least/i.test(msg)
    || /Registration failed/i.test(msg)
    || /Invalid (or expired )?(refresh token|MFA token|auth code)/i.test(msg)
    || /code is required/i.test(msg)
  ) {
    return { status: "400 Bad Request", message: msg };
  }

  // 上記に当てはまらない throw は予期せぬ内部エラー扱い
  return {
    status: "500 Internal Server Error",
    message: config.isDevelopment ? msg : "Internal server error",
  };
}

// ── App 生成 ──────────────────────────────────────────────

/** 一般 app と workload TLS app が共有する HTTP 補助関数。 */
export const httpHelpers = { readBody, jsonResponse, getRemoteIp, classifyError };

/**
 * 一般認証の app。 TLS 設定の有無にかかわらず常に平文 (uWS.App) で、
 * workload ルートは tls=false として拒否する。 workload の TLS 待受は
 * http/workload-listener.ts が別ポートで立てる。
 */
export function createApp() {
  const app = uWS.App();
  registerWorkloadRoutes(app, httpHelpers, false);
  registerMfaRoutes(app, { readBody, jsonResponse, getRemoteIp, classifyError });
  registerOnsiteRoutes(app, { readBody, jsonResponse, getRemoteIp, classifyError });
  registerVenueRegistrationRoutes(app, { readBody, jsonResponse, getRemoteIp, classifyError });
  registerVobRoutes(app, { readBody, jsonResponse, classifyError });
  registerGlabGithubRoutes(app, { readBody, jsonResponse, classifyError });

  // ── CORS preflight ──────────────────────────────────────
  for (const path of ["/oidc/token", "/oidc/register", "/oidc/introspect", "/oidc/revoke", MCP_CHALLENGE_PATH]) {
    app.options(path, (res) => {
      res.cork(() => res.writeStatus("204 No Content")
        .writeHeader("Access-Control-Allow-Origin", "*")
        .writeHeader("Access-Control-Allow-Methods", "POST, OPTIONS")
        .writeHeader("Access-Control-Allow-Headers", "Content-Type, Authorization")
        .end());
    });
  }
  app.options("/*", (res) => {
    res.cork(() => {
      res.writeStatus("204 No Content")
        .writeHeader("Access-Control-Allow-Origin", config.frontendUrl)
        .writeHeader("Access-Control-Allow-Methods", "GET, POST, PUT, DELETE, OPTIONS")
        .writeHeader(
          "Access-Control-Allow-Headers",
          "Content-Type, Authorization, X-Cernere-Action-Proof, X-Cernere-Rotation-Id, X-Cernere-Step-Up",
        )
        .writeHeader("Access-Control-Allow-Credentials", "true")
        .end();
    });
  });

  // ── WebSocket: /auth ────────────────────────────────────
  app.ws<WsUserData>("/auth", {
    // 未認証のゲストも張れる口なので 1 MiB に抑える。 ゲストはさらに ws/handler.ts で 16 KiB。
    maxPayloadLength: 1024 * 1024,
    idleTimeout: 120,

    upgrade: async (res, req, context) => {
      const query = req.getQuery();
      const params = new URLSearchParams(query);
      const ip = getRemoteIp(res, req);

      const secWsKey = req.getHeader("sec-websocket-key");
      const secWsProtocol = req.getHeader("sec-websocket-protocol");
      const secWsExtensions = req.getHeader("sec-websocket-extensions");

      // header 優先、 URL クエリは deprecated fallback。
      const { creds, echo } = parseWsAuthProtocol(secWsProtocol);
      const token = creds.get("bearer") ?? params.get("token") ?? undefined;
      const sessionId = creds.get("session") ?? params.get("session_id") ?? undefined;
      if (!creds.size && (params.get("token") || params.get("session_id"))) {
        devLog("ws.auth.credentialInQuery.deprecated", { path: "/auth", ip });
      }
      // header 認証時は echo したスキーム名のみ返す (値を含む生ヘッダは返さない)。
      // 認識できないときは何も選ばない。 生ヘッダ ("foo, bar" 等) をそのまま返すと
      // クライアントが提示した集合の要素にならず、 RFC 6455 違反でハンドシェイクが
      // 落ちる (query fallback の利用者は subprotocol を提示していない)。
      const echoProtocol = echo ?? "";

      let aborted = false;
      res.onAborted(() => { aborted = true; });

      const auth = await resolveWsAuth(token, sessionId);
      if (aborted) return;

      // 資格情報なしはゲスト。接続元ごと・全体の同時接続数に上限を置く (ws/guest-limits.ts)。
      const guestSource = auth ? undefined : (ip ?? "anon");
      if (guestSource !== undefined && !guestSlots.acquire(guestSource)) {
        res.cork(() => { res.writeStatus("429 Too Many Requests").end("Too many guest connections"); });
        return;
      }
      const userData: WsUserData = auth
        ? { userId: auth.userId, sessionId: auth.sessionId, isGuest: false, promoted: false, closed: false, ip }
        : { userId: "", sessionId: `guest_${crypto.randomUUID()}`, isGuest: true, promoted: false, closed: false, ip, guestSlot: guestSource };

      res.cork(() => {
        res.upgrade(userData, secWsKey, echoProtocol, secWsExtensions, context);
      });
    },

    open: (ws) => { handleWsOpen(ws); },
    message: (ws, message) => { handleWsMessage(ws, message); },
    close: (ws) => { handleWsClose(ws); },
  });

  // ── WebSocket: /ws/project (プロジェクト認証経由) ───────
  app.ws<ProjectWsUserData>("/ws/project", {
    maxPayloadLength: 16 * 1024 * 1024,
    idleTimeout: 120,

    upgrade: async (res, req, context) => {
      const query = req.getQuery();
      const params = new URLSearchParams(query);
      const ip = getRemoteIp(res, req);

      const secWsKey = req.getHeader("sec-websocket-key");
      const secWsProtocol = req.getHeader("sec-websocket-protocol");
      const secWsExtensions = req.getHeader("sec-websocket-extensions");

      const { creds, echo } = parseWsAuthProtocol(secWsProtocol);
      const token = creds.get("bearer") ?? params.get("token") ?? undefined;
      if (!creds.size && params.get("token")) {
        devLog("ws.auth.credentialInQuery.deprecated", { path: "/ws/project", ip });
      }
      // 提示された集合に無い値は選ばない (RFC 6455)。
      const echoProtocol = echo ?? "";

      let aborted = false;
      res.onAborted(() => { aborted = true; });

      const claims = await resolveProjectWsAuth(token);
      if (aborted) return;

      if (!claims) {
        logProjectWsRejected(token ? "invalid or expired project token" : "missing project token", { ip });
        res.cork(() => {
          res.writeStatus("401 Unauthorized").end("Invalid project token");
        });
        return;
      }

      const userData: ProjectWsUserData = {
        clientId: claims.sub,
        projectKey: claims.projectKey,
        credentialGeneration: claims.credentialGeneration ?? 0,
        tokenExpiresAt: claims.exp,
        connectionId: `proj_${crypto.randomUUID()}`,
        closed: false,
      };

      res.cork(() => {
        res.upgrade(userData, secWsKey, echoProtocol, secWsExtensions, context);
      });
    },

    open: (ws) => { handleProjectWsOpen(ws); },
    message: (ws, message) => { handleProjectWsMessage(ws, message); },
    close: (ws) => { handleProjectWsClose(ws); },
  });

  // ── WebSocket: /auth/composite-ws (ticket 認証) ─────────
  // 資格情報検証済みセッションのチケットでアップグレード。
  // デバイス fingerprint / 本人確認コードのやり取りを担う。
  app.ws<CompositeWsUserData>("/auth/composite-ws", {
    maxPayloadLength: 1 * 1024 * 1024,
    idleTimeout: 60,

    upgrade: async (res, req, context) => {
      const query = req.getQuery();
      const params = new URLSearchParams(query);
      const ip = getRemoteIp(res, req);

      const secWsKey = req.getHeader("sec-websocket-key");
      const secWsProtocol = req.getHeader("sec-websocket-protocol");
      const secWsExtensions = req.getHeader("sec-websocket-extensions");

      const { creds, echo } = parseWsAuthProtocol(secWsProtocol);
      const ticket = creds.get("ticket") ?? params.get("ticket") ?? undefined;
      if (!creds.size && params.get("ticket")) {
        devLog("ws.auth.credentialInQuery.deprecated", { path: "/auth/composite-ws", ip });
      }
      // 提示された集合に無い値は選ばない (RFC 6455)。
      const echoProtocol = echo ?? "";

      let aborted = false;
      res.onAborted(() => { aborted = true; });

      const session = await resolveCompositeTicket(ticket);
      if (aborted) return;

      if (!session) {
        res.cork(() => {
          res.writeStatus("401 Unauthorized").end("Invalid or expired ticket");
        });
        return;
      }

      const userData: CompositeWsUserData = {
        ticket: session.ticket,
        userId: session.user.userId,
        closed: false,
      };

      res.cork(() => {
        res.upgrade(userData, secWsKey, echoProtocol, secWsExtensions, context);
      });
    },

    open: (ws) => { void handleCompositeAuthOpen(ws); },
    message: (ws, message) => { void handleCompositeAuthMessage(ws, message); },
    close: (ws) => { handleCompositeAuthClose(ws); },
  });

  // ── Action authentication: fresh passkey → one-shot proof ──
  app.post("/api/auth/action/:phase", async (res, req) => {
    const phase = req.getParameter(0) ?? "";
    const authHeader = req.getHeader("authorization") ?? "";
    let aborted = false;

    try {
      // onAborted は readBody に渡して一本化する (先に登録しても readBody の登録で上書きされ aborted が立たない)。
      const body = await readBody(res, DEFAULT_MAX_BODY_BYTES, () => { aborted = true; });
      if (aborted) return;
      const result = await handleActionAuthRoute(phase, body, authHeader);
      jsonResponse(res, result.status, result.data);
    } catch (err) {
      if (aborted) return;
      const { status, message, code } = classifyError(err);
      jsonResponse(res, status, code ? { error: message, code } : { error: message });
    }
  });

  // ── アカウント連携 (引き継ぎメニュー): POST /api/federation/:action ──
  // spec/plan/2026-10-15-account-federation-design.md §4。device 側の一部は未ログインで呼べる (IP レート制限)。
  app.post("/api/federation/:action", async (res, req) => {
    const action = req.getParameter(0) ?? "";
    const authHeader = req.getHeader("authorization") ?? "";
    const actionProof = req.getHeader("x-cernere-action-proof") ?? "";
    const userAgent = req.getHeader("user-agent") ?? undefined;
    const ip = getRemoteIp(res, req);
    let aborted = false;

    try {
      const raw = await readBody(res, 8192, () => { aborted = true; });
      if (aborted) return;
      let body: unknown;
      try { body = JSON.parse(raw || "{}"); } catch { throw AppError.badRequest("Invalid JSON"); }
      const result = await handleFederationRoute(action, body, authHeader, actionProof, { ip, userAgent });
      // 引き継ぎの token / deviceSecret / 4 桁を返す応答があるので保存させない。
      jsonResponse(res, result.status, result.data, [], NO_STORE_HEADERS);
    } catch (err) {
      if (aborted) return;
      const { status, message, code } = classifyError(err);
      if (status === "500 Internal Server Error") devError("http.federation.500", err, { action, ip });
      jsonResponse(res, status, code ? { error: message, code } : { error: message });
    }
  });

  // ── kiosk 向け限定 authCode 交換 ────────────────────────
  // service token 必須。 refreshToken を返さない代わりに userId と 15 分の
  // accessToken だけを渡す (共有端末に長期資格情報を残さないため)。
  app.post("/api/auth/code/exchange", async (res, req) => {
    const authHeader = req.getHeader("authorization") ?? "";
    let aborted = false;

    try {
      // body は { code } だけ。 大きな payload を読み込む理由が無いので上限を絞る。
      const body = await readBody(res, 4096, () => { aborted = true; });
      if (aborted) return;
      const result = await handleAuthCodeExchange(body, authHeader);
      jsonResponse(res, result.status, result.data, [], result.headers);
    } catch (err) {
      if (aborted) return;
      const { status, message, code } = classifyError(err);
      jsonResponse(res, status, code ? { error: message, code } : { error: message });
    }
  });

  // ── Auth REST: POST /api/auth/:action ───────────────────
  app.post("/api/auth/service/:action", async (res, req) => {
    const action = req.getParameter(0) ?? "";
    const authHeader = req.getHeader("authorization") ?? "";
    let aborted = false;
    try {
      const body = await readBody(res, 32_768, () => { aborted = true; });
      if (aborted) return;
      const result = await handleCompositeServiceRoute(action, body, authHeader);
      if (!aborted) jsonResponse(res, result.status, result.data, [], NO_STORE_HEADERS);
    } catch (error) {
      if (aborted) return;
      const { status, message, code } = classifyError(error);
      jsonResponse(res, status, code ? { error: message, code } : { error: message }, [], NO_STORE_HEADERS);
    }
  });
  app.post("/api/auth/exchange/self", async (res, req) => {
    const origin = req.getHeader("origin") ?? "";
    let aborted = false;
    try {
      const body = await readBody(res, 4096, () => { aborted = true; });
      if (aborted) return;
      const result = await handleAuthRoute("exchange/self", body, "", { origin });
      if (!aborted) jsonResponse(res, result.status, result.data, [], NO_STORE_HEADERS);
    } catch (error) {
      if (aborted) return;
      const { status, message, code } = classifyError(error);
      jsonResponse(res, status, code ? { error: message, code } : { error: message }, [], NO_STORE_HEADERS);
    }
  });
  app.post("/api/auth/:action", async (res, req) => {
    const action = req.getParameter(0) ?? "";
    const authHeader = req.getHeader("authorization") ?? "";
    const actionProof = req.getHeader("x-cernere-action-proof") ?? "";
    const userAgent = req.getHeader("user-agent") ?? undefined;
    // authCode の交換で Cernere 自身の画面からかを確かめる (uWS の req は await の前にしか読めない)。
    const origin = req.getHeader("origin") ?? "";
    const ip = getRemoteIp(res, req);
    let aborted = false;

    devLog("http.auth.begin", { action, ip, userAgent });
    try {
      const body = await readBody(res, DEFAULT_MAX_BODY_BYTES, () => { aborted = true; });
      if (aborted) return;
      devLog("http.auth.body", { action, bodyLen: body.length });
      const result = await handleAuthRoute(action, body, authHeader, { ip, userAgent, actionProof, origin });
      devLog("http.auth.ok", { action, status: result.status });
      jsonResponse(res, result.status, result.data, result.cookies);
    } catch (err) {
      if (aborted) return;
      const { status, message, code } = classifyError(err);
      if (status === "500 Internal Server Error") {
        devError("http.auth.500", err, { action, ip });
        console.error(`[http] auth/${action} 500:`, err);
      } else {
        devLog("http.auth.error", { action, status, message });
      }
      jsonResponse(res, status, code ? { error: message, code } : { error: message });
    }
  });

  // ── Device Credential: POST /api/auth/device/:action ────
  // 無操作ログイン / ローテーション / 端末失効
  // (spec/plan/passkey-default-authentication.md §10 / §11)。
  // GET を用意しないのは、 silent login を副作用の無いメソッドに見せないため。
  app.post("/api/auth/device/:action", async (res, req) => {
    const action = req.getParameter(0) ?? "";
    const authHeader = req.getHeader("authorization") ?? "";
    const cookieHeader = req.getHeader("cookie") ?? "";
    const origin = req.getHeader("origin") ?? "";
    const host = req.getHeader("host") ?? "";
    const rotationId = req.getHeader("x-cernere-rotation-id") ?? "";
    const ip = getRemoteIp(res, req);
    let aborted = false;

    devLog("http.device.begin", { action, ip });
    try {
      const body = await readBody(res, 4096, () => { aborted = true; });
      if (aborted) return;
      const result = await handleDeviceRoute(action, body, authHeader, {
        cookieHeader,
        origin,
        hostname: requestHostname(host),
        rotationId,
        ip,
      });
      devLog("http.device.ok", { action, status: result.status });
      jsonResponse(res, result.status, result.data, result.cookies);
    } catch (err) {
      if (aborted) return;
      const { status, message, code } = classifyError(err);
      if (status === "500 Internal Server Error") {
        devError("http.device.500", err, { action, ip });
        console.error(`[http] device/${action} 500:`, err);
      } else {
        devLog("http.device.error", { action, status, message });
      }
      jsonResponse(res, status, code ? { error: message, code } : { error: message });
    }
  });

  // ── Passkey (WebAuthn): POST /api/auth/passkey/:action ──
  app.post("/api/auth/passkey/:action", async (res, req) => {
    const action = req.getParameter(0) ?? "";
    const authHeader = req.getHeader("authorization") ?? "";
    const actionProof = req.getHeader("x-cernere-action-proof") ?? "";
    const userAgent = req.getHeader("user-agent") ?? undefined;
    // Device Credential Cookie の属性判定に要求ホストが要る (§10.1)。
    const origin = req.getHeader("origin") ?? "";
    const host = req.getHeader("host") ?? "";
    const ip = getRemoteIp(res, req);
    const deviceIp = getRemoteIp(res, req, true);
    let aborted = false;

    devLog("http.passkey.begin", { action, ip, userAgent });
    try {
      const body = await readBody(res, DEFAULT_MAX_BODY_BYTES, () => { aborted = true; });
      if (aborted) return;
      const hostname = requestHostname(host);
      const result = await handlePasskeyRoute(action, body, authHeader, { ip, userAgent, hostname, origin, deviceIp }, "", actionProof);
      devLog("http.passkey.ok", { action, status: result.status });
      // 端末追加の QR URL やリカバリーコードなど、一度きりの秘密を返す応答がある。
      jsonResponse(res, result.status, result.data, result.cookies, NO_STORE_HEADERS);
    } catch (err) {
      if (aborted) return;
      const { status, message, code } = classifyError(err);
      if (status === "500 Internal Server Error") {
        devError("http.passkey.500", err, { action, ip });
        console.error(`[http] passkey/${action} 500:`, err);
      } else {
        devLog("http.passkey.error", { action, status, message });
      }
      jsonResponse(res, status, code ? { error: message, code } : { error: message });
    }
  });

  // ── Passkey export (GET): bulk 公開鍵取得 (admin/service 限定) ──
  // Ostiarius 等の会場ゲートウェイがオフライン検証用に登録済み passkey の
  // 公開鍵を取得する。 GET なので body は無く、 ?project=<key> を query で受ける。
  // CONTRACTS.md §2 / handlePasskeyRoute("export")。
  app.get("/api/auth/passkey/export", async (res, req) => {
    const authHeader = req.getHeader("authorization") ?? "";
    const query = req.getQuery() ?? "";
    const ip = getRemoteIp(res, req);
    let aborted = false;
    res.onAborted(() => { aborted = true; });

    devLog("http.passkey.export.begin", { ip });
    try {
      const result = await handlePasskeyRoute("export", "", authHeader, { ip }, query);
      if (aborted) return;
      devLog("http.passkey.export.ok", { status: result.status });
      jsonResponse(res, result.status, result.data);
    } catch (err) {
      if (aborted) return;
      const { status, message, code } = classifyError(err);
      if (status === "500 Internal Server Error") {
        devError("http.passkey.export.500", err, { ip });
        console.error("[http] passkey/export 500:", err);
      } else {
        devLog("http.passkey.export.error", { status, message });
      }
      jsonResponse(res, status, code ? { error: message, code } : { error: message });
    }
  });

  // ── Face consent / failed-consent revocation / roster ─────
  // 顔テンプレートと顔写真は Cernere に存在しない (正本は施設 kiosk の Ostiarius)。
  // ここで受けるのは同意記録・失効指示・名簿だけで、認可と保存境界は各 handler に閉じる。
  const registerFaceConsentRoute = (method: "get" | "post" | "delete", url: string, path: string) => {
    const handler = async (res: uWS.HttpResponse, req: uWS.HttpRequest) => {
      const authHeader = req.getHeader("authorization") ?? "";
      const query = req.getQuery() ?? "";
      const readsBody = method === "post";
      let aborted = false;
      if (!readsBody) res.onAborted(() => { aborted = true; });
      try {
        // 同意・撤回の payload は小さい。生体情報を運ばないので 16 KiB で足りる。
        const body = readsBody ? await readBody(res, 16_384, () => { aborted = true; }) : "";
        if (aborted) return;
        const result = await handleFaceConsentRoute(method.toUpperCase(), path, body, authHeader, query);
        jsonResponse(res, result.status, result.data);
      } catch (err) {
        if (aborted) return;
        const { status, message, code } = classifyError(err);
        jsonResponse(res, status, code ? { error: message, code } : { error: message });
      }
    };
    switch (method) {
      case "get": app.get(url, handler); break;
      case "post": app.post(url, handler); break;
      case "delete": app.del(url, handler); break;
    }
  };
  registerFaceConsentRoute("get", "/api/identity/face-consent/policy", "policy");
  registerFaceConsentRoute("post", "/api/identity/face-consent", "consent");
  registerFaceConsentRoute("delete", "/api/identity/face-consent", "consent");
  registerFaceConsentRoute("get", "/api/identity/face-consent/status", "status");
  registerFaceConsentRoute("post", "/api/identity/face-consent/revoke", "consent/revoke");
  registerFaceConsentRoute("get", "/api/identity/face-consents", "consents");

  // 失効指示の pull と名簿は GET のみ。body を読まない。
  app.get("/api/identity/face-revocations", async (res, req) => {
    const authHeader = req.getHeader("authorization") ?? "";
    const query = req.getQuery() ?? "";
    let aborted = false;
    res.onAborted(() => { aborted = true; });
    try {
      const result = await handleFaceRevocationRoute("GET", authHeader, query);
      if (aborted) return;
      jsonResponse(res, result.status, result.data);
    } catch (err) {
      if (aborted) return;
      const { status, message, code } = classifyError(err);
      jsonResponse(res, status, code ? { error: message, code } : { error: message });
    }
  });

  app.get("/api/identity/roster", async (res, req) => {
    const authHeader = req.getHeader("authorization") ?? "";
    const query = req.getQuery() ?? "";
    let aborted = false;
    res.onAborted(() => { aborted = true; });
    try {
      const result = await handleIdentityRosterRoute("GET", authHeader, query);
      if (aborted) return;
      jsonResponse(res, result.status, result.data);
    } catch (err) {
      if (aborted) return;
      const { status, message, code } = classifyError(err);
      jsonResponse(res, status, code ? { error: message, code } : { error: message });
    }
  });

  // ── Project schema export (GET): スキーマ定義 shape のみ (admin/service 限定) ──
  // Foedus (クロスサービス契約/PII レビューア) がコミット済み JSON の代わりに
  // レビュー時にライブでスキーマ shape (カラム名/型/module) を取得するための
  // エンドポイント。 PII フィールド構造を恒久的な git 記録として残さないための
  // 変更。 project_data_<key> の実データ行は返さない (project-schema-handler.ts /
  // exportProjectSchemaDefinitions を参照)。 ?key=<projectKey> で単一プロジェクトに
  // 絞り込み可能 (省略時は active 全件)。
  app.get("/api/admin/projects/schema-export", async (res, req) => {
    const authHeader = req.getHeader("authorization") ?? "";
    const query = req.getQuery() ?? "";
    const ip = getRemoteIp(res, req);
    let aborted = false;
    res.onAborted(() => { aborted = true; });

    devLog("http.project.schema-export.begin", { ip });
    try {
      const result = await exportProjectSchemas(authHeader, query);
      if (aborted) return;
      devLog("http.project.schema-export.ok", { status: result.status });
      jsonResponse(res, result.status, result.data);
    } catch (err) {
      if (aborted) return;
      const { status, message, code } = classifyError(err);
      if (status === "500 Internal Server Error") {
        devError("http.project.schema-export.500", err, { ip });
        console.error("[http] admin/projects/schema-export 500:", err);
      } else {
        devLog("http.project.schema-export.error", { status, message });
      }
      jsonResponse(res, status, code ? { error: message, code } : { error: message });
    }
  });

  // ── Composite Auth: POST /api/auth/composite/:action ────
  app.post("/api/auth/composite/:action", async (res, req) => {
    const action = req.getParameter(0) ?? "";
    const userAgent = req.getHeader("user-agent") ?? undefined;
    const origin = req.getHeader("origin") ?? "";
    const ip = getRemoteIp(res, req);
    let aborted = false;

    devLog("http.composite.begin", { action, ip, userAgent });
    try {
      const body = await readBody(res, DEFAULT_MAX_BODY_BYTES, () => { aborted = true; });
      if (aborted) return;
      devLog("http.composite.body", { action, bodyLen: body.length });
      const result = await handleCompositeRoute(action, body, { ip, userAgent, origin });
      devLog("http.composite.ok", { action, status: result.status });
      jsonResponse(res, result.status, result.data);
    } catch (err) {
      if (aborted) return;
      const { status, message, code } = classifyError(err);
      if (status === "500 Internal Server Error") {
        devError("http.composite.500", err, { action, ip });
        console.error(`[http] composite/${action} 500:`, err);
      } else {
        devLog("http.composite.error", { action, status, message });
      }
      jsonResponse(res, status, code ? { error: message, code } : { error: message });
    }
  });

  // ── サービスの権限確認 (同意): /consent 画面 ───────────
  // spec/plan/2026-10-15-service-consent-design.md §4.2。ticket は使い切りで、継続先は ticket の中だけ。
  const registerConsentRoute = (method: "get" | "post", url: string, action: "ticket" | "decide") => {
    const handler = async (res: uWS.HttpResponse, req: uWS.HttpRequest) => {
      const authHeader = req.getHeader("authorization") ?? "";
      const origin = req.getHeader("origin") ?? "";
      const query = req.getQuery() ?? "";
      let aborted = false;
      if (method === "get") res.onAborted(() => { aborted = true; });
      try {
        const body = method === "post" ? await readBody(res, 16_384, () => { aborted = true; }) : "";
        if (aborted) return;
        const result = await handleConsentRoute(action, { body, query, authHeader, origin });
        if (aborted) return;
        jsonResponse(res, result.status, result.data);
      } catch (err) {
        if (aborted) return;
        const { status, message, code } = classifyError(err);
        jsonResponse(res, status, code ? { error: message, code } : { error: message });
      }
    };
    if (method === "get") app.get(url, handler); else app.post(url, handler);
  };
  registerConsentRoute("get", "/api/consent/ticket", "ticket");
  registerConsentRoute("post", "/api/consent/decide", "decide");

  // ── Composite Auth: GET /api/auth/composite/allowed-origins ──
  // フロント (CompositeLoginPage / CompositeCallbackPage) が authCode の送信先
  // (postMessage origin / redirect_uri) を forward 前に検証するための許可リスト。
  // 権威はサーバ側 config。 許可リストは秘密ではないため認証不要・キャッシュ可。
  app.get("/api/auth/composite/allowed-origins", async (res, req) => {
    const deviceIp = getRemoteIp(res, req, true);
    const deviceProof = config.deviceSessionsEnabled && !!deviceIp && deviceIp !== "::1" && !deviceIp.startsWith("127.");
    let aborted = false;
    res.onAborted(() => { aborted = true; });
    try {
      const origins = await compositeAllowedOrigins();
      if (!aborted) jsonResponse(res, "200 OK", { origins, deviceProof }, [], NO_STORE_HEADERS);
    } catch {
      if (!aborted) jsonResponse(res, "503 Service Unavailable", { error: "Composite policy unavailable" }, [], NO_STORE_HEADERS);
    }
  });

  // ── Auth REST: GET /api/auth/me ─────────────────────────
  app.get("/api/auth/me", async (res, req) => {
    const authHeader = req.getHeader("authorization") ?? "";
    let aborted = false;
    res.onAborted(() => { aborted = true; });

    try {
      const result = await handleAuthRoute("me", "", authHeader);
      if (aborted) return;
      jsonResponse(res, result.status, result.data);
    } catch (err) {
      if (aborted) return;
      jsonResponse(res, "401 Unauthorized", { error: (err as Error).message });
    }
  });

  // ── OAuth callbacks ─────────────────────────────────────
  app.get("/auth/github/login", (res, req) => handleOAuthRoute(res, req, "github", "login"));
  app.get("/auth/github/callback", (res, req) => handleOAuthRoute(res, req, "github", "callback"));
  app.get("/auth/google/login", (res, req) => handleOAuthRoute(res, req, "google", "login"));
  app.get("/auth/google/callback", (res, req) => handleOAuthRoute(res, req, "google", "callback"));
  // Discord は link 専用 (login 経路なし)。
  app.get("/auth/discord/callback", (res, req) => handleOAuthRoute(res, req, "discord", "callback"));

  // ── PASETO 公開鍵 (well-known) ────────────────────────────
  // service (= Memoria Hub 等) が起動時 + 定期 fetch して project-token を
  // local verify するための public key。 認証不要・キャッシュ可。
  // Issue #91 / Phase 1 を参照。
  app.get("/.well-known/cernere-public-key", (res) => {
    const keys = getPublicKeys();
    res.cork(() => {
      res.writeHeader("cache-control", "public, max-age=600");
      jsonResponse(res, "200 OK", { keys });
    });
  });

  // ── OIDC Provider (OpenID Connect IdP) ───────────────────
  // Cernere を IdP とする RP (Cloudflare Access 等) 向け。 spec/feature/oidc-provider.md。
  app.get("/.well-known/openid-configuration", (res) => handleOidcDiscovery(res));
  app.get("/.well-known/oauth-authorization-server", (res) => handleOidcDiscovery(res));
  app.get("/.well-known/jwks.json", (res) => handleOidcJwks(res));
  app.get("/oidc/authorize", (res, req) => handleOidcAuthorize(res, req));
  app.post("/oidc/token", (res, req) => handleOidcToken(res, req));
  app.post("/oidc/register", (res, req) => handleMcpOidcPost("register", res, req));
  app.post("/oidc/introspect", (res, req) => handleMcpOidcPost("introspect", res, req));
  app.post("/oidc/revoke", (res, req) => handleMcpOidcPost("revoke", res, req));
  app.post(MCP_CHALLENGE_PATH, (res, req) => handleMcpOidcPost("challenge", res, req));
  app.get("/oidc/userinfo", (res, req) => handleOidcUserinfo(res, req));
  // consent はフロント (/oidc/consent) が仲介する。
  app.get("/api/auth/oidc/request", (res, req) => handleOidcConsentInfo(res, req));
  app.post("/api/auth/oidc/approve", (res, req) => handleOidcApprove(res, req));
  app.post("/api/auth/oidc/deny", (res, req) => handleOidcDeny(res, req));

  // ── Health check ────────────────────────────────────────
  app.get("/health", (res) => {
    jsonResponse(res, "200 OK", {
      status: "ok",
      service: "cernere",
      version: process.env.npm_package_version ?? "0.2.0",
      timestamp: new Date().toISOString(),
    });
  });

  // ── 404 ─────────────────────────────────────────────────
  app.any("/*", (res) => {
    jsonResponse(res, "404 Not Found", { error: "Not found" });
  });

  return app;
}

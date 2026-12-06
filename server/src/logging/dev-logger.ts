/**
 * 開発時詳細ログ
 *
 * `NODE_ENV=development` または `CERNERE_DEV_LOG=true` のときだけ有効。
 * 認証フロー / DB アクセス / WS 状態遷移などの中間ステップを 1 行ずつ
 * 標準出力に吐く。本番では完全に抑制する (パフォーマンス & ログ量対策)。
 *
 * 環境変数:
 *   CERNERE_DEV_LOG=true   ... 本番 NODE_ENV でも強制有効化
 *   CERNERE_DEV_LOG=false  ... development でも無効化
 */

import { config } from "../config.js";

function shouldLog(): boolean {
  const explicit = process.env.CERNERE_DEV_LOG;
  if (explicit === "true" || explicit === "1") return true;
  if (explicit === "false" || explicit === "0") return false;
  return config.isDevelopment;
}

const ENABLED = shouldLog();
const SENSITIVE_QUERY_RELATION =
  /\b(?:workload_(?:principals|keys|grants|tokens)|mcp_(?:grants|refresh_tokens|device_keys)|oidc_clients|volputas_survey_(?:responses|answers)|users|user_profiles|user_data_optouts|managed_projects|project_definition_history|refresh_sessions|enterprise_connections|enterprise_identities)\b/i;

function safeStringify(value: unknown): string {
  if (value === undefined) return "";
  try {
    if (typeof value === "string") return value;
    return JSON.stringify(value);
  } catch {
    return String(value);
  }
}

/**
 * Survey answers, common profiles and user grants can be sensitive. Keep query shape
 * observable in development without placing identifiers or answer values in
 * either Drizzle's logger or postgres.js's lower-level debug callback.
 */
export function formatDevQueryParams(query: string, params: unknown[]): string {
  if (params.length === 0) return "";
  if (SENSITIVE_QUERY_RELATION.test(query)) {
    return ` -- params: [REDACTED count=${params.length}]`;
  }
  return ` -- params: ${safeStringify(params)}`;
}

/** 1 行詳細ログ (dev のみ). 第二引数はオブジェクトを JSON 化して付与 */
export function devLog(label: string, data?: Record<string, unknown>): void {
  if (!ENABLED) return;
  const payload = data ? ` ${safeStringify(data)}` : "";
  console.log(`[dev] ${label}${payload}`);
}

/** dev でのみエラーをスタックトレース付きで出力 */
export function devError(label: string, err: unknown, data?: Record<string, unknown>): void {
  if (!ENABLED) return;
  const stack = err instanceof Error ? err.stack ?? err.message : String(err);
  const payload = data ? ` ${safeStringify(data)}` : "";
  console.error(`[dev] ${label}${payload}\n${stack}`);
}

/** dev で使う Drizzle 用 logger (drizzle({ ..., logger }) に渡す) */
export const drizzleDevLogger = ENABLED
  ? {
      logQuery(query: string, params: unknown[]): void {
        const paramsStr = formatDevQueryParams(query, params);
        console.log(`[db] ${query}${paramsStr}`);
      },
    }
  : undefined;

export const DEV_LOG_ENABLED = ENABLED;

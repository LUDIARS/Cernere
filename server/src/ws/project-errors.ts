import { AppError, isDatabaseError } from "../error.js";

const VOLUPTAS_SURVEY_MODULE = "voluptas_survey";

export function publicProjectCommandError(
  module: string,
  error: unknown,
): string {
  if (module === VOLUPTAS_SURVEY_MODULE) {
    return "Voluptas survey command failed";
  }
  // DB の例外は文言を出さない。業務エラーの文言はそのまま返す。
  if (error instanceof Error && error.message && !isDatabaseError(error)) return error.message;
  return "Project command failed";
}

/** 失敗の種類。呼ぶ側は文言ではなくこれで分ける。 */
export interface ProjectCommandFailure {
  code: string;
  /** 要求を変えずに、時間を置いて送り直せば通りうるか。副作用が起きていないことの保証ではない。 */
  retryable: boolean;
}

const FAILURE_NAMES: Record<number, string> = {
  400: "invalid_request", 401: "unauthenticated", 403: "forbidden", 404: "not_found", 409: "conflict", 410: "gone",
  413: "too_large", 422: "unprocessable", 429: "rate_limited", 501: "not_implemented", 502: "upstream_failed", 503: "unavailable",
};

export function classifyProjectFailure(error: unknown): ProjectCommandFailure {
  if (isDatabaseError(error)) return { code: "unavailable", retryable: true };
  if (!(error instanceof AppError)) return { code: "internal", retryable: false };
  const retryable = [429, 502, 503].includes(error.statusCode);
  return { code: error.code || (FAILURE_NAMES[error.statusCode] ?? "internal"), retryable };
}

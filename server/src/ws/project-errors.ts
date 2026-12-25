import { isDatabaseError } from "../error.js";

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

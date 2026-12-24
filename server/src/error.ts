/**
 * アプリケーションエラー型
 */

export class AppError extends Error {
  constructor(
    public readonly statusCode: number,
    message: string,
    /**
     * 機械可読なエラー識別子。
     *
     * クライアントに message の文言解析をさせないための構造化フィールド
     * (spec/plan/passkey-default-authentication.md §11.4)。 同じ 401 でも
     * 「Cookie を消してパスキーへ」 と「消さずに再試行」 では動作が変わるため、
     * 分岐に足るのは status ではなく code の方。
     */
    public readonly code?: string,
  ) {
    super(message);
    this.name = "AppError";
  }

  /** code 付きで返す。 statusCode は既存の分類をそのまま使う。 */
  static withCode(statusCode: number, code: string, msg: string) {
    return new AppError(statusCode, msg, code);
  }

  static badRequest(msg: string) { return new AppError(400, msg); }
  static unauthorized(msg: string) { return new AppError(401, msg); }
  static forbidden(msg: string) { return new AppError(403, msg); }
  static notFound(msg: string) { return new AppError(404, msg); }
  static conflict(msg: string) { return new AppError(409, msg); }
  /** 入力形式は妥当だが内容を処理できない (顔が写っていない写真など)。 */
  static unprocessable(msg: string) { return new AppError(422, msg); }
  static internal(msg: string) { return new AppError(500, msg); }
  /** 依存する鍵 / 外部サービスが未設定・到達不能で fail closed するとき。 */
  static serviceUnavailable(msg: string) { return new AppError(503, msg); }
}

/** drizzle のクエリ失敗 (DrizzleQueryError) か、pg の SQLSTATE を持つ例外か。 */
export function isDatabaseError(err: unknown): boolean {
  if (!(err instanceof Error)) return false;
  if (err.name === "DrizzleQueryError" || err.message.startsWith("Failed query")) return true;
  const sqlState = (value: unknown) =>
    typeof (value as { code?: unknown })?.code === "string" && /^[0-9A-Z]{5}$/.test((value as { code: string }).code);
  return sqlState(err) || sqlState((err as { cause?: unknown }).cause);
}

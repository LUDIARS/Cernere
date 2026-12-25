import { createHash } from "node:crypto";

const LABEL_CHARS = 12;

/**
 * 記録の中で接続を見分ける短い印。ログと operation_logs の session_id に書く。
 * 番号の SHA-256 の先頭 12 文字 (native/src/app/session_store.cpp の session_log_label と同じ値)。
 */
export function sessionLogLabel(sessionId: string): string {
  return createHash("sha256").update(sessionId).digest("hex").slice(0, LABEL_CHARS);
}

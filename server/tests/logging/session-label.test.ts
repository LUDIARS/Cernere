import { describe, expect, it, vi } from "vitest";
import { sessionLogLabel } from "../../src/logging/session-label.js";

process.env.LOG_AUTH_FILE = "false";
const SESSION_ID = "00000000-0000-4000-8000-000000000001";
// native/tests/app_session_registry_tests.cpp と同じ値。
const LABEL = "11e594f48195";

describe("接続の記録", () => {
  it("番号ごとに決まった印になる", () => {
    expect(sessionLogLabel(SESSION_ID)).toBe(LABEL);
    expect(sessionLogLabel(`${SESSION_ID}x`)).not.toBe(LABEL);
  });

  it("接続と切断の行に、番号でなく印を書く", async () => {
    const { logUserWsConnect, logUserWsDisconnect } = await import("../../src/logging/auth-logger.js");
    const lines: string[] = [];
    const spy = vi.spyOn(console, "log").mockImplementation((...args) => { lines.push(args.join(" ")); });
    logUserWsConnect("user", SESSION_ID);
    logUserWsDisconnect("user", SESSION_ID);
    spy.mockRestore();
    expect(lines).toHaveLength(2);
    for (const line of lines) {
      expect(line).toContain(LABEL);
      expect(line).not.toContain(SESSION_ID);
    }
  });
});

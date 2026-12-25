import { beforeEach, describe, expect, it, vi } from "vitest";
import { hashRefreshToken } from "../../src/auth/token-hash.js";
import { refreshSessions, users } from "../../src/db/schema.js";

const USER = "11111111-1111-4111-8111-111111111111";
type Row = Record<string, unknown> & { rotatedAt: Date | null; refreshToken: string };
const data = vi.hoisted(() => ({ rows: [] as Record<string, unknown>[], isTakenAfterRead: false }));

vi.mock("../../src/db/connection.js", () => {
  const current = () => data.rows[0];
  const queries = {
    select: () => ({ from: (table: unknown) => ({ where: () => ({ limit: async () => {
      if (table === users) return [{ id: "user", role: "general", authEpoch: 0, mfaRevision: 0 }];
      if (table !== refreshSessions) throw new Error("Unexpected DB read");
      const row = { ...current() };
      if (data.isTakenAfterRead) current()!.rotatedAt = new Date();
      return [row];
    } }) }) }),
    update: () => ({ set: (patch: object) => ({ where: () => ({ returning: async () => {
      if (current()!.rotatedAt) return [];
      Object.assign(current()!, patch);
      return [{ id: current()!.id }];
    } }) }) }),
    insert: () => ({ values: async (row: Record<string, unknown>) => { data.rows.push({ rotatedAt: null, ...row }); } }),
    delete: () => ({ where: async () => { data.rows.length = 0; } }),
  };
  return { db: { ...queries, transaction: async (run: (tx: typeof queries) => Promise<unknown>) => run(queries) } };
});
vi.mock("../../src/auth/jwt.js", async (original) => ({
  ...await original<typeof import("../../src/auth/jwt.js")>(),
  generateTokenPair: async () => ({ accessToken: "access", refreshToken: "next", authEpoch: 0 }),
}));

import { handleAuthRoute } from "../../src/http/auth-handler.js";

const refresh = () => handleAuthRoute("refresh", JSON.stringify({ refreshToken: "first" }), "");
const session = () => data.rows[0] as Row;

beforeEach(() => {
  data.isTakenAfterRead = false;
  data.rows = [{
    id: "22222222-2222-4222-8222-222222222222", userId: USER, refreshToken: hashRefreshToken("first"), rotatedAt: null,
    expiresAt: new Date(Date.now() + 60_000), authEpoch: 0, authentication: null, deviceId: null,
  }];
});

describe("refresh token の交換", () => {
  it("新しい token を渡し、前の token を使用済みにする", async () => {
    await expect(refresh()).resolves.toMatchObject({ data: { accessToken: "access", refreshToken: "next" } });
    expect(session().rotatedAt).toBeInstanceOf(Date);
    expect(data.rows).toHaveLength(2);
  });

  it("使った直後の再提示は断り、session を残す", async () => {
    await refresh();
    await expect(refresh()).rejects.toMatchObject({ statusCode: 409, code: "refresh_conflict" });
    expect(data.rows).toHaveLength(2);
  });

  it("読んだ後に使われた token では、新しい session を作らない", async () => {
    data.isTakenAfterRead = true;
    await expect(refresh()).rejects.toMatchObject({ statusCode: 409, code: "refresh_conflict" });
    expect(data.rows).toHaveLength(1);
  });

  it("時間がたってからの再提示では、すべての session を失効させる", async () => {
    session().rotatedAt = new Date(Date.now() - 11_000);
    await expect(refresh()).rejects.toThrow("reuse detected");
    expect(data.rows).toHaveLength(0);
  });
});

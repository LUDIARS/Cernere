import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import { refreshBrowserAccessToken } from "../../../frontend/src/lib/browser-refresh";

const stored = new Map<string, string>();
const storage = {
  getItem: (key: string) => stored.get(key) ?? null,
  setItem: (key: string, value: string) => { stored.set(key, value); },
  removeItem: (key: string) => { stored.delete(key); },
};
const answer = (status: number, before: () => void = () => {}) => vi.stubGlobal("fetch", vi.fn(async () => {
  before();
  return { ok: status === 200, status, json: async () => ({ accessToken: "a2", refreshToken: "r2" }) };
}));

beforeEach(() => {
  stored.clear();
  stored.set("accessToken", "a1");
  stored.set("refreshToken", "r1");
  vi.stubGlobal("localStorage", storage);
  vi.stubGlobal("sessionStorage", storage);
  vi.stubGlobal("navigator", {});
});
afterEach(() => { vi.unstubAllGlobals(); });

describe("画面の token の更新", () => {
  it("受け取った組を保存する", async () => {
    answer(200);
    await expect(refreshBrowserAccessToken()).resolves.toBe(true);
    expect(stored.get("refreshToken")).toBe("r2");
  });

  it("別の画面が先に替えていれば、保存された token を使う", async () => {
    answer(409, () => { stored.set("refreshToken", "other"); });
    await expect(refreshBrowserAccessToken()).resolves.toBe(true);
    expect(stored.get("refreshToken")).toBe("other");
  });

  it("重なっただけなら token を消さない", async () => {
    answer(409);
    await expect(refreshBrowserAccessToken()).resolves.toBe(false);
    expect(stored.get("refreshToken")).toBe("r1");
  });

  it("認められなければ token を消す", async () => {
    answer(401);
    await expect(refreshBrowserAccessToken()).resolves.toBe(false);
    expect(stored.has("refreshToken")).toBe(false);
  });
});

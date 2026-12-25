import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

const listeners = new Set<(message: Record<string, unknown>) => void>();
const sent: Record<string, unknown>[] = [];
let connected = true;
vi.mock("../../../frontend/src/lib/ws-client", () => ({
  wsClient: {
    onMessage: (listener: (message: Record<string, unknown>) => void) => { listeners.add(listener); return () => listeners.delete(listener); },
    send: (message: Record<string, unknown>) => { if (connected) sent.push(message); return connected; },
  },
}));
vi.mock("../../../frontend/src/lib/browser-token-store", () => ({ getAccessToken: () => "token", getRefreshToken: () => null, usesDeviceSession: () => false }));
vi.mock("../../../frontend/src/lib/browser-refresh", () => ({ refreshBrowserAccessToken: async () => false }));

type Reply = { status?: number; body: unknown } | Error;
const step = (unit: string, status: string, kind?: string) => ({ unit, name: `step-${unit.replaceAll(".", "-")}`, status, seq: 1, ...(kind ? { error: { kind, retryable: false } } : {}) });
const envelope = (chainState: string, extra: object = {}) => ({ chain: "c", call: "1", seq: 3, chainState, trace: [step("1", chainState === "pending" ? "running" : chainState)], ...extra });
const supported: Reply = { status: 404, body: { error: { code: "CHAIN_NOT_FOUND", retryable: false, message: "x" } } };

/** 決めた順に答えるサーバー。 */
function server(...replies: Reply[]) {
  const calls: { url: string; init: RequestInit }[] = [];
  vi.stubGlobal("fetch", async (url: string, init: RequestInit = {}) => {
    calls.push({ url, init });
    const reply = replies.shift();
    if (!reply) throw new Error(`unexpected request ${url}`);
    if (reply instanceof Error) throw reply;
    return new Response(JSON.stringify(reply.body), { status: reply.status ?? 200 });
  });
  return calls;
}
const push = (message: Record<string, unknown>) => { for (const listener of [...listeners]) listener(message); };

async function load() {
  vi.resetModules();
  return import("../../../frontend/src/lib/chain-client");
}

describe("runChain", () => {
  beforeEach(() => { vi.useFakeTimers(); connected = true; sent.length = 0; listeners.clear(); });
  afterEach(() => { vi.useRealTimers(); vi.unstubAllGlobals(); });
  const previous = vi.fn(async () => "previous");
  beforeEach(() => { previous.mockClear(); });

  it("この形を持たないサーバーでは、今までの操作を使う", async () => {
    const calls = server({ status: 404, body: { error: "Not found" } });
    const { runChain } = await load();
    expect(await runChain({ path: "/api/x", fields: {}, previous })).toBe("previous");
    expect(calls).toHaveLength(1);
  });

  it("すぐ終われば data を返し、項目と ctx と証明を送る", async () => {
    const calls = server(supported, { body: envelope("succeeded", { data: { ok: true } }) });
    const { runChain } = await load();
    expect(await runChain({ path: "/api/x", fields: { userId: "u" }, previous, proof: async () => "p" })).toEqual({ ok: true });
    const body = JSON.parse(calls[1]!.init.body as string) as { userId: string; ctx: Record<string, unknown> };
    expect(body).toMatchObject({ userId: "u", ctx: { call: "1", unitLimit: 256 } });
    expect(body.ctx.chain).toMatch(/^[0-9a-f-]{36}$/);
    expect(calls[1]!.init.headers).toMatchObject({ Authorization: "Bearer token", "X-Cernere-Action-Proof": "p" });
    expect(previous).not.toHaveBeenCalled();
  });

  it("応答が届かなければ、同じ chain で出し直す", async () => {
    const calls = server(supported, new Error("network"), { body: envelope("succeeded", { data: 1 }) });
    const { runChain } = await load();
    const result = runChain({ path: "/api/x", fields: {}, previous });
    await vi.runAllTimersAsync();
    expect(await result).toBe(1);
    expect(calls[2]!.init.body).toBe(calls[1]!.init.body);
  });

  it("途中なら WebSocket で続きを受け、段の様子を知らせる", async () => {
    server(supported, { body: envelope("pending") });
    const { runChain } = await load();
    const seen: string[] = [];
    const result = runChain({ path: "/api/x", fields: {}, previous, onProgress: (steps) => { seen.push(steps.map((s) => `${s.unit}:${s.status}`).join(" ")); } });
    await vi.waitFor(() => { expect(sent).toHaveLength(1); });
    expect(sent[0]).toMatchObject({ type: "chain.read", call: "1", afterSeq: 3 });
    const requestId = sent[0]!.requestId;
    push({ type: "chain.push", requestId: 999, envelope: envelope("failed") });
    push({ type: "chain.response", requestId, envelope: envelope("pending", { trace: [step("1.1", "running")] }) });
    push({ type: "chain.push", requestId, envelope: envelope("succeeded", { data: "done", trace: [step("1.1", "succeeded"), step("1", "succeeded")] }) });
    expect(await result).toBe("done");
    expect(seen).toEqual(["1:running", "1:running 1.1:running", "1:succeeded 1.1:succeeded"]);
    expect(listeners.size).toBe(0);
  });

  it("WebSocket が無いか黙っていれば、HTTPS で読み直す", async () => {
    connected = false;
    const calls = server(supported, { body: envelope("pending") }, new Error("network"), { body: envelope("succeeded", { data: 2 }) });
    const { runChain } = await load();
    const result = runChain({ path: "/api/x", fields: {}, previous });
    await vi.runAllTimersAsync();
    expect(await result).toBe(2);
    expect(calls[3]!.url).toMatch(/^\/api\/chains\/[0-9a-f-]{36}\/1\?afterSeq=3$/);
  });

  it("失敗は、失敗した段の理由から文を作る", async () => {
    server(supported, { body: envelope("failed", { trace: [step("1", "failed", "child-failed"), step("1.1", "failed", "transition-invalid")] }) });
    const { runChain, chainFailure } = await load();
    await expect(runChain({ path: "/api/x", fields: {}, previous, messages: { "transition-invalid": "今はできません" } })).rejects.toThrow("今はできません");
    expect(chainFailure("timed_out", [])).toMatchObject({ kind: "timed_out", message: expect.stringContaining("時間内に") as string });
    expect(chainFailure("failed", []).message).toContain("失敗しました");
  });

  it("ログイン前の操作は、始めから終わりまで同じ鍵で読み、WebSocket を使わない", async () => {
    const calls = server(supported, { body: envelope("pending") }, { body: envelope("succeeded", { data: 3 }) });
    const { runChain } = await load();
    const result = runChain({ path: "/api/x", fields: {}, previous, guest: true });
    await vi.runAllTimersAsync();
    expect(await result).toBe(3);
    expect(sent).toHaveLength(0);
    const keys = calls.map((call) => (call.init.headers as Record<string, string>)["X-Cernere-Chain-Key"]);
    expect(keys[0]).toMatch(/^[\w-]{43}$/);
    expect(new Set(keys).size).toBe(1);
    expect(calls.every((call) => !("Authorization" in (call.init.headers as Record<string, string>)))).toBe(true);
  });

  it("中継の失敗は出し直して読み直し、出し直した後の断りでは、今までの操作を使わない", async () => {
    connected = false;
    const relay: Reply = { status: 502, body: "Bad gateway" };
    server(supported, relay, { body: envelope("pending") }, relay, { body: envelope("succeeded", { data: 4 }) },
      new Error("network"), { status: 503, body: { error: { code: "CHAIN_UNAVAILABLE", retryable: true, message: "止めています" } } });
    const { runChain } = await load();
    const first = runChain({ path: "/api/x", fields: {}, previous });
    await vi.runAllTimersAsync();
    expect(await first).toBe(4);
    const second = expect(runChain({ path: "/api/x", fields: {}, previous })).rejects.toThrow("止めています");
    await vi.runAllTimersAsync();
    await second;
    expect(previous).not.toHaveBeenCalled();
  });

  it("結果が消えたか、読めないままなら、確かめるように伝えて終わる", async () => {
    connected = false;
    server(supported, { body: envelope("pending") }, { status: 410, body: { error: { code: "CHAIN_GONE", retryable: false, message: "x" } } },
      { body: envelope("pending") }); // この後は、全部つながらない
    const { runChain } = await load();
    for (let i = 0; i < 2; ++i) {
      const ended = expect(runChain({ path: "/api/x", fields: {}, previous })).rejects.toMatchObject({ kind: "result-gone" });
      await vi.runAllTimersAsync();
      await ended;
    }
  });

  it("始める前に断られたら、その文を出す。記録の置き場が無いときだけ、今までの操作を使う", async () => {
    server(supported, { status: 403, body: { error: { code: "FORBIDDEN", retryable: false, message: "GLab leader or above is required" } } },
      { status: 503, body: { error: { code: "CHAIN_UNAVAILABLE", retryable: true, message: "x" } } });
    const { runChain } = await load();
    await expect(runChain({ path: "/api/x", fields: {}, previous })).rejects.toThrow("GLab leader or above is required");
    expect(previous).not.toHaveBeenCalled();
    expect(await runChain({ path: "/api/x", fields: {}, previous, proof: async () => "p" })).toBe("previous");
  });
});

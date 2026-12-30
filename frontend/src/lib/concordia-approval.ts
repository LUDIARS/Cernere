// Domain: authentication
export type Step = "authorize" | "bind";
const orgHash = "e87cb45c05ad389d58904ea398345c24b50f46c15d412d0f671e66b766247d39";

// Bind only to an independently trusted HTTPS receiver. Ex #9's HTTP listener is not a receiver.
export function configured(receiver: string, site: string): boolean {
  if (!/^https:\/\/127\.0\.0\.1:[1-9][0-9]{0,4}$/.test(receiver) || !/^[a-z0-9-]{1,96}$/.test(site)) return false;
  try { return new URL(receiver).origin === receiver; } catch { return false; }
}

export function matches(t: Record<string, unknown>, step: Step, site: string) {
  return t.iss === "cernere" && t.aud === "excubitor" && t.kind === "settings" &&
    t.sub === "owner" && Array.isArray(t.scope) && t.scope.length === 1 && t.scope[0] === "vault:manage" &&
    t.service === "concordia" && t.site === site && t.action === step + "-concordia-mode" &&
    t.key === "CONCORDIA_MODE" && t.valueSha256 === orgHash;
}

export function acknowledged(message: unknown, id: string, site: string, step?: Step): boolean {
  if (!message || typeof message !== "object") return false;
  const data = message as Record<string, unknown>;
  if (data.id !== id || data.site !== site) return false;
  if (!step) return data.type === "ready";
  if (data.type !== "result" || data.op !== step + "-concordia-mode" || data.status !== 200 ||
      !data.result || typeof data.result !== "object") return false;
  const result = data.result as Record<string, unknown>;
  return step === "authorize" ? result.authorized === true : result.saved === true && result.bound === true;
}

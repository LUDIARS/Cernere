const orgHash = "e87cb45c05ad389d58904ea398345c24b50f46c15d412d0f671e66b766247d39";
function configured(receiver, site) {
  if (!/^https:\/\/127\.0\.0\.1:[1-9][0-9]{0,4}$/.test(receiver) || !/^[a-z0-9-]{1,96}$/.test(site)) return false;
  try {
    return new URL(receiver).origin === receiver;
  } catch {
    return false;
  }
}
function matches(t, step, site) {
  return t.iss === "cernere" && t.aud === "excubitor" && t.kind === "settings" && t.sub === "owner" && Array.isArray(t.scope) && t.scope.length === 1 && t.scope[0] === "vault:manage" && t.service === "concordia" && t.site === site && t.action === step + "-concordia-mode" && t.key === "CONCORDIA_MODE" && t.valueSha256 === orgHash;
}
function acknowledged(message, id, site, step) {
  if (!message || typeof message !== "object") return false;
  const data = message;
  if (data.id !== id || data.site !== site) return false;
  if (!step) return data.type === "ready";
  if (data.type !== "result" || data.op !== step + "-concordia-mode" || data.status !== 200 || !data.result || typeof data.result !== "object") return false;
  const result = data.result;
  return step === "authorize" ? result.authorized === true : result.saved === true && result.bound === true;
}
export {
  acknowledged,
  configured,
  matches
};

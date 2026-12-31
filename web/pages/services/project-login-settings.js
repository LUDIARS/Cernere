function isRegistrableOrigin(value) {
  try {
    const url = new URL(value);
    if (url.origin !== value || url.username || url.password || url.hostname.includes("*")) return false;
    const loopback = url.hostname === "localhost" || url.hostname.endsWith(".localhost") || url.hostname === "[::1]" || /^127(?:\.\d{1,3}){3}$/.test(url.hostname);
    return url.protocol === "https:" && !loopback;
  } catch {
    return false;
  }
}
function readLoginSettings(definition) {
  const origins = definition?.composite_origins;
  const hub = definition?.hub_url;
  return {
    compositeOrigins: Array.isArray(origins) ? origins.filter((o) => typeof o === "string") : [],
    hubUrl: typeof hub === "string" ? hub : null
  };
}
function parseLoginSettings(originsText, hubUrlText) {
  const errors = [];
  const origins = [];
  for (const line of originsText.split(/\r?\n/)) {
    const value = line.trim().replace(/\/+$/, "");
    if (!value) continue;
    if (!isRegistrableOrigin(value)) {
      errors.push(`戻り先 "${line.trim()}" は https のオリジン (例 https://example.com) にしてください`);
      continue;
    }
    if (!origins.includes(value)) origins.push(value);
  }
  if (origins.length > 100) errors.push("戻り先は 100 個までです");
  const hub = hubUrlText.trim().replace(/\/+$/, "");
  if (hub && !isRegistrableOrigin(hub)) errors.push(`hub_url "${hubUrlText.trim()}" は https のオリジンにしてください`);
  if (errors.length > 0) return { ok: false, errors };
  return { ok: true, settings: { compositeOrigins: origins, hubUrl: hub || null } };
}
function withLoginSettings(definition, settings) {
  return {
    ...definition,
    composite_origins: settings.compositeOrigins,
    ...settings.hubUrl ? { hub_url: settings.hubUrl } : {}
  };
}
function credentialEnvNames(projectKey) {
  const prefix = projectKey.toLowerCase() === "aedilis" ? "EXCUBITOR" : projectKey.toUpperCase().replace(/[^A-Z0-9]/g, "_");
  return { clientId: `${prefix}_CERNERE_CLIENT_ID`, clientSecret: `${prefix}_CERNERE_CLIENT_SECRET` };
}
export {
  credentialEnvNames,
  isRegistrableOrigin,
  parseLoginSettings,
  readLoginSettings,
  withLoginSettings
};

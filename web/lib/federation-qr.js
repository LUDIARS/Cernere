function readJoinToken(value, base = globalThis.location?.origin ?? "https://cernere.invalid") {
  const text = value.trim();
  if (!text) return null;
  if (/^[A-Za-z0-9_-]{16,512}$/.test(text)) return text;
  try {
    const url = new URL(text, base);
    const token = new URLSearchParams(url.hash.replace(/^#/, "")).get("t") ?? url.searchParams.get("t");
    return token && /^[A-Za-z0-9_-]{16,512}$/.test(token) ? token : null;
  } catch {
    return null;
  }
}
function joinUrlKind(value, base = globalThis.location?.origin ?? "https://cernere.invalid") {
  try {
    const url = new URL(value.trim(), base);
    if (url.pathname.endsWith("/federate/approve")) return "approve";
    if (url.pathname.endsWith("/federate/join")) return "join";
  } catch {
  }
  return null;
}
export {
  joinUrlKind,
  readJoinToken
};

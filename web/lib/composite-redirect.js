async function fetchAllowedOrigins() {
  try {
    const res = await fetch("/api/auth/composite/allowed-origins");
    if (!res.ok) return [];
    const data = await res.json();
    return Array.isArray(data.origins) ? data.origins : [];
  } catch {
    return [];
  }
}
function isTargetAllowed(target, allowedOrigins) {
  if (!target) return false;
  let origin;
  try {
    origin = new URL(target).origin;
  } catch {
    return false;
  }
  if (!origin || origin === "null") return false;
  return allowedOrigins.includes(origin);
}
export {
  fetchAllowedOrigins,
  isTargetAllowed
};

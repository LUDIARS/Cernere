const KEY = "cernere.pendingDisplayName";
const MAX_DISPLAY_NAME = 80;
function normalizeDisplayName(raw) {
  const trimmed = raw.trim();
  if (!trimmed || trimmed.length > MAX_DISPLAY_NAME) return null;
  return trimmed;
}
function savePendingDisplayName(name, storage = safeSession()) {
  try {
    storage?.setItem(KEY, name);
  } catch {
  }
}
function takePendingDisplayName(storage = safeSession()) {
  try {
    const value = storage?.getItem(KEY) ?? null;
    return value === null ? null : normalizeDisplayName(value);
  } catch {
    return null;
  }
}
function clearPendingDisplayName(storage = safeSession()) {
  try {
    storage?.removeItem(KEY);
  } catch {
  }
}
function safeSession() {
  try {
    return typeof sessionStorage === "undefined" ? null : sessionStorage;
  } catch {
    return null;
  }
}
export {
  MAX_DISPLAY_NAME,
  clearPendingDisplayName,
  normalizeDisplayName,
  savePendingDisplayName,
  takePendingDisplayName
};

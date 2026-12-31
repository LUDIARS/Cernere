const STORAGE_KEY = "cernere.google.oidc.state";
function read() {
  const raw = sessionStorage.getItem(STORAGE_KEY);
  if (!raw) return null;
  try {
    const value = JSON.parse(raw);
    if (!value || typeof value !== "object") return null;
    const { state, redirect } = value;
    if (typeof state !== "string" || !state) return null;
    return { state, redirect: typeof redirect === "string" ? redirect : null };
  } catch {
    return null;
  }
}
function createGoogleBrowserState(redirect = null) {
  const state = crypto.randomUUID();
  sessionStorage.setItem(STORAGE_KEY, JSON.stringify({ state, redirect }));
  return state;
}
function consumeGoogleBrowserState(state) {
  const stored = read();
  if (!state || !stored || state !== stored.state) return { ok: false, redirect: null };
  sessionStorage.removeItem(STORAGE_KEY);
  return { ok: true, redirect: stored.redirect };
}
export {
  consumeGoogleBrowserState,
  createGoogleBrowserState
};

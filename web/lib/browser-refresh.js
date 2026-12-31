import { clearTokens, getRefreshToken, setTokens, usesDeviceSession } from "./browser-token-store.js";
const API_BASE = "";
const CONFLICT_WAIT_MS = 500;
let pending = null;
async function deviceRefresh() {
  const rotationId = sessionStorage.getItem("cernere_rotation_id") ?? crypto.randomUUID();
  sessionStorage.setItem("cernere_rotation_id", rotationId);
  for (let attempt = 0; attempt < 2; attempt++) {
    const response = await fetch(API_BASE + "/api/auth/device/session", {
      method: "POST",
      credentials: "include",
      headers: { "Content-Type": "application/json", "X-Cernere-Rotation-Id": rotationId },
      body: "{}",
      signal: AbortSignal.timeout(1e4)
    });
    if (response.status === 409 && attempt === 0) {
      await new Promise((resolve) => setTimeout(resolve, 250));
      continue;
    }
    if (!response.ok) {
      if (response.status === 401) clearTokens();
      return false;
    }
    const data = await response.json();
    setTokens(data.accessToken, "");
    sessionStorage.removeItem("cernere_rotation_id");
    return true;
  }
  return false;
}
async function refresh() {
  try {
    if (usesDeviceSession()) return await deviceRefresh();
    const refreshToken = getRefreshToken();
    if (!refreshToken) return false;
    const response = await fetch(API_BASE + "/api/auth/refresh", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ refreshToken }),
      signal: AbortSignal.timeout(1e4)
    });
    if (!response.ok) {
      if (response.status === 409) await new Promise((resolve) => setTimeout(resolve, CONFLICT_WAIT_MS));
      const latest = getRefreshToken();
      if (latest && latest !== refreshToken) return true;
      if (response.status === 401) clearTokens();
      return false;
    }
    const data = await response.json();
    setTokens(data.accessToken, data.refreshToken);
    return true;
  } catch {
    return false;
  }
}
function refreshBrowserAccessToken() {
  if (pending) return pending;
  const run = async () => navigator.locks ? await navigator.locks.request("cernere-session-refresh", refresh) : await refresh();
  const flight = run().finally(() => {
    pending = null;
  });
  pending = flight;
  return flight;
}
async function logoutDeviceSession() {
  const response = await fetch(API_BASE + "/api/auth/device/logout", {
    method: "POST",
    credentials: "include",
    headers: { "Content-Type": "application/json" },
    body: "{}",
    signal: AbortSignal.timeout(1e4)
  });
  if (!response.ok) throw new Error("端末のログアウトを確認できませんでした。再試行してください。");
}
export {
  logoutDeviceSession,
  refreshBrowserAccessToken
};

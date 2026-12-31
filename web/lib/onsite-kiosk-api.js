import { getAccessToken } from "./browser-token-store.js";
import { refreshBrowserAccessToken } from "./browser-refresh.js";
const API_BASE = "";
async function adminRequest(path, payload) {
  let token = getAccessToken();
  if (!token && await refreshBrowserAccessToken()) token = getAccessToken();
  if (!token) throw new Error("ログインし直してください。");
  const response = await fetch(`${API_BASE}/api/admin/onsite-kiosks${path}`, {
    method: payload === void 0 ? "GET" : "POST",
    headers: { "Content-Type": "application/json", Authorization: `Bearer ${token}` },
    ...payload === void 0 ? {} : { body: JSON.stringify(payload) },
    cache: "no-store",
    signal: AbortSignal.timeout(15e3)
  });
  const data = await response.json().catch(() => ({}));
  if (!response.ok) throw new Error(data.error ?? "kiosk 登録の処理に失敗しました。");
  return data;
}
const onsiteKioskApi = {
  list: async () => (await adminRequest("")).kiosks,
  register: async (input) => (await adminRequest("", input)).kiosk,
  revoke: async (lanId) => (await adminRequest(`/${encodeURIComponent(lanId)}/revoke`, {})).kiosk
};
export {
  onsiteKioskApi
};

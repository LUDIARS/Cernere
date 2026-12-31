import { authorizeAction } from "./action-auth.js";
import { getAccessToken } from "./browser-token-store.js";
import { refreshBrowserAccessToken } from "./browser-refresh.js";
const API_BASE = "";
async function mfaRequest(action, payload, proof) {
  let token = getAccessToken();
  if (!token && await refreshBrowserAccessToken()) token = getAccessToken();
  if (!token) throw new Error("ログインし直してください。");
  const response = await fetch(`${API_BASE}/api/auth/mfa/${action}`, {
    method: payload === void 0 ? "GET" : "POST",
    headers: {
      "Content-Type": "application/json",
      Authorization: `Bearer ${token}`,
      ...proof ? { "X-Cernere-Action-Proof": proof } : {}
    },
    ...payload === void 0 ? {} : { body: JSON.stringify(payload) },
    cache: "no-store",
    signal: AbortSignal.timeout(15e3)
  });
  const data = await response.json();
  if (!response.ok) throw new Error(data.error ?? "MFA の処理に失敗しました。");
  return data;
}
const mfaApi = {
  status: () => mfaRequest("status"),
  begin: (password) => mfaRequest("manage/begin", { password }),
  async beginWithPasskey(userId) {
    const proof = await authorizeAction("mfa.manage", userId);
    return mfaRequest("manage/begin", {}, proof);
  },
  verify: (mfaToken, method, code) => mfaRequest("manage/verify", { mfaToken, method, code }),
  send: (mfaToken) => mfaRequest("manage/send-code", { mfaToken, method: "email" }),
  totpSetup: (managementToken) => mfaRequest("totp/setup", { managementToken }),
  emailSetup: (managementToken) => mfaRequest("email/setup", { managementToken }),
  change: (managementToken, method, enable, code = "") => mfaRequest(`${method}/${enable ? "enable" : "disable"}`, { managementToken, code })
};
export {
  mfaApi
};

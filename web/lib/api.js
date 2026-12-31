const API_BASE = "";
import { startRegistration } from "./webauthn.js";
import { authorizeAction } from "./action-auth.js";
import { rememberRegisteredPasskeyCookie } from "./login-cookie.js";
import { getAccessToken, getRefreshToken, setTokens, clearTokens, usesDeviceSession } from "./browser-token-store.js";
import { refreshBrowserAccessToken as refreshAccessToken, logoutDeviceSession } from "./browser-refresh.js";
const INFRA_COOKIE_NAMES = new Set(["__cf_bm", "_cfuvid", "cf_clearance", "__cflb", "__cfruid"]);
function hasAccessRecord() {
  try {
    if (localStorage.getItem("cernere_returning")) return true;
    if (localStorage.getItem("accessToken") || localStorage.getItem("user")) return true;
    if (typeof document !== "undefined") {
      const meaningful = document.cookie.split(";").map((c) => c.split("=")[0]?.trim()).filter((name) => name && !INFRA_COOKIE_NAMES.has(name));
      if (meaningful.length > 0) return true;
    }
  } catch {
  }
  return false;
}
function getStoredUser() {
  const raw = localStorage.getItem("user");
  if (!raw) return null;
  try {
    return JSON.parse(raw);
  } catch {
    return null;
  }
}
function setStoredUser(user) {
  localStorage.setItem("user", JSON.stringify(user));
}
async function request(path, options = {}) {
  const url = `${API_BASE}${path}`;
  const headers = {
    "Content-Type": "application/json",
    ...options.headers || {}
  };
  if (!getAccessToken() && usesDeviceSession()) await refreshAccessToken();
  const token = getAccessToken();
  if (token) {
    headers["Authorization"] = `Bearer ${token}`;
  }
  let res = await fetch(url, { ...options, headers });
  if (res.status === 401 && (getRefreshToken() || usesDeviceSession())) {
    const refreshed = await refreshAccessToken();
    if (refreshed) {
      headers["Authorization"] = `Bearer ${getAccessToken()}`;
      res = await fetch(url, { ...options, headers });
    }
  }
  if (!res.ok) {
    const body = await res.json().catch(() => ({}));
    throw new Error(body.error || `HTTP ${res.status}`);
  }
  return res.json();
}
const auth = {
  async logout() {
    if (usesDeviceSession()) {
      try {
        await logoutDeviceSession();
      } finally {
        clearTokens();
      }
      return;
    }
    const refreshToken = getRefreshToken();
    try {
      await fetch(`${API_BASE}/api/auth/logout`, {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ refreshToken })
      });
    } catch {
    }
    clearTokens();
  },
  async me() {
    return request("/api/auth/me");
  },
  // ── Passkey (WebAuthn / Face ID / Touch ID / Windows Hello / Android 生体 / 物理キー) ──
  /** 現在のユーザに passkey を新規登録する。 ブラウザが OS の生体認証ダイアログを開く */
  async passkeyRegister(nickname, options) {
    const complete = await this.preparePasskeyRegistration(nickname, options);
    return complete();
  },
  /** Prepare authorization first; invoke the returned operation directly from a fresh click. */
  async preparePasskeyRegistration(nickname, options) {
    const existing = await this.passkeyList();
    const currentUser = getStoredUser();
    if (existing.items.length > 0 && !currentUser) {
      throw new Error("Current user is unavailable");
    }
    const proof = existing.items.length > 0 ? await authorizeAction("passkey.register", currentUser.id) : void 0;
    const opts = await request("/api/auth/passkey/register-begin", {
      method: "POST",
      headers: proof ? { "X-Cernere-Action-Proof": proof } : void 0,
      body: JSON.stringify({})
    });
    let used = false;
    const expiresAt = Date.now() + 12e4;
    return async () => {
      if (used || Date.now() >= expiresAt) throw new Error("登録の準備が期限切れです。もう一度、登録を準備してください。");
      used = true;
      const response = await startRegistration({ optionsJSON: options?.platformOnly ? { ...opts, authenticatorSelection: { ...opts.authenticatorSelection, authenticatorAttachment: "platform" } } : opts });
      const result = await request("/api/auth/passkey/register-finish", {
        method: "POST",
        body: JSON.stringify({ response, nickname: nickname ?? null })
      });
      if (result.ok === true && result.credentialId) rememberRegisteredPasskeyCookie();
      return result;
    };
  },
  async passkeyList() {
    return request("/api/auth/passkey/list", { method: "POST", body: "{}" });
  },
  /** composite authCode を自分 (Cernere frontend) のトークンに交換する。
   *  /login を composite フローへ一本化した際の self モード完了処理。 */
  async exchangeAuthCode(code, codeVerifier) {
    const res = await fetch(`${API_BASE}/api/auth/exchange/self`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ code, code_verifier: codeVerifier })
    });
    const data = await res.json();
    if (!res.ok || !data.accessToken) throw new Error(data.error || "Auth code exchange failed");
    setTokens(data.accessToken, data.refreshToken);
    setStoredUser({
      id: data.user.id,
      name: data.user.displayName,
      email: data.user.email || "",
      role: data.user.role
    });
    return data;
  },
  async passkeyDelete(id) {
    const proof = await authorizeAction("passkey.delete", id);
    return request("/api/auth/passkey/delete", {
      method: "POST",
      headers: { "X-Cernere-Action-Proof": proof },
      body: JSON.stringify({ id })
    });
  },
  // ── MFA ──────────────────────────────────────
  // MFA の状態取得と要素の登録/解除は mfaApi (lib/mfa-api.ts) を直接使う。
  // management token を扱う経路をひとつに保つため、ここには再輸出を置かない。
  async mfaSmsSetup(phoneNumber) {
    await request("/api/auth/mfa/sms/setup", {
      method: "POST",
      body: JSON.stringify({ phoneNumber })
    });
  },
  async mfaSmsVerifyPhone(code) {
    await request("/api/auth/mfa/sms/verify-phone", {
      method: "POST",
      body: JSON.stringify({ code })
    });
  },
  async mfaSmsEnable() {
    await request("/api/auth/mfa/sms/enable", { method: "POST" });
  },
  async mfaSmsDisable() {
    await request("/api/auth/mfa/sms/disable", { method: "POST" });
  },
  // ── フェデレーション (アカウントリンク) ──────
  async startLinkProvider(provider, requireStepUp) {
    const proof = requireStepUp ? await authorizeAction("oauth.link", provider) : void 0;
    const result = await request("/api/auth/link", {
      method: "POST",
      credentials: "include",
      headers: proof ? { "X-Cernere-Action-Proof": proof } : void 0,
      body: JSON.stringify({ provider })
    });
    return result.authorizationUrl;
  },
  async unlinkProvider(provider, requireStepUp) {
    const proof = requireStepUp ? await authorizeAction("oauth.unlink", provider) : void 0;
    await request("/api/auth/unlink", {
      method: "POST",
      headers: proof ? { "X-Cernere-Action-Proof": proof } : void 0,
      body: JSON.stringify({ provider })
    });
  }
};
const faceConsents = {
  /**
   * 自分の顔認証同意の一覧。顔テンプレート・顔写真は Cernere に無く (正本は施設の
   * 受付端末)、ここで見えるのは「どの施設にいつ同意したか」だけ。
   */
  status() {
    return request("/api/identity/face-consent/status");
  },
  /** 同意を撤回する。施設の端末にある登録は失効指示の同期で削除される。 */
  revoke(facilityId) {
    const suffix = facilityId ? `?facilityId=${encodeURIComponent(facilityId)}` : "";
    return request(`/api/identity/face-consent${suffix}`, { method: "DELETE" });
  }
};
const oidc = {
  async getRequest(requestId) {
    const token = getAccessToken();
    const res = await fetch(`${API_BASE}/api/auth/oidc/request?request_id=${encodeURIComponent(requestId)}`, {
      credentials: "include",
      headers: token ? { Authorization: `Bearer ${token}` } : {}
    });
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || "Failed to load authorization request");
    return data;
  },
  /** recommended: 許可した推奨の権限キー。省略は保存済みの同意で進める (consent_mode off の RP は無視される) */
  async approve(requestId, recommended, mcpPermissions) {
    const token = getAccessToken();
    const res = await fetch(`${API_BASE}/api/auth/oidc/approve`, {
      method: "POST",
      headers: { "Content-Type": "application/json", ...token ? { Authorization: `Bearer ${token}` } : {} },
      credentials: "include",
      body: JSON.stringify({ request_id: requestId, recommended, mcp_permissions: mcpPermissions })
    });
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || "Authorization failed");
    return data;
  },
  async deny(requestId) {
    const res = await fetch(`${API_BASE}/api/auth/oidc/deny`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      credentials: "include",
      body: JSON.stringify({ request_id: requestId })
    });
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || "Failed to deny authorization");
    return data;
  }
};
import { wsClient } from "./ws-client.js";
const profile = {
  async getMyProfile() {
    return wsClient.sendCommand("profile", "get");
  },
  /** 表示名 (初回ログイン後に入れる。SPEC-DISPLAY-NAME-DEFERRED) */
  async setDisplayName(displayName) {
    return wsClient.sendCommand("profile", "set_display_name", { displayName });
  },
  async updateMyProfile(body) {
    return wsClient.sendCommand("profile", "update", body);
  },
  async updatePrivacy(privacy) {
    await wsClient.sendCommand("profile", "update_privacy", { privacy });
  },
  async getPublicProfile(userId) {
    return wsClient.sendCommand("user", "get_profile", { userId });
  }
};
const optouts = {
  async list() {
    return wsClient.sendCommand("profile", "list_optouts");
  },
  async create(body) {
    if (body.categoryKey.startsWith("module:")) {
      const moduleKey = body.categoryKey.slice("module:".length);
      await wsClient.sendCommand("managed_project", "optout", {
        projectKey: body.serviceId,
        moduleKey
      });
    } else {
      await wsClient.sendCommand("profile", "optout", body);
    }
    return {
      message: "Opt-out created",
      optout: { serviceId: body.serviceId, categoryKey: body.categoryKey, optedOutAt: (new Date()).toISOString() }
    };
  },
  async remove(body) {
    if (body.categoryKey.startsWith("module:")) {
      const moduleKey = body.categoryKey.slice("module:".length);
      await wsClient.sendCommand("managed_project", "remove_optout", {
        projectKey: body.serviceId,
        moduleKey
      });
    } else {
      await wsClient.sendCommand("profile", "remove_optout", body);
    }
    return { message: "Opt-out removed" };
  }
};
const managedProjects = {
  async myData(projectKey) {
    return wsClient.sendCommand("managed_project", "my_data", { projectKey });
  },
  async myDataAll() {
    return wsClient.sendCommand("managed_project", "my_data_all");
  },
  async myOptouts(projectKey) {
    return wsClient.sendCommand("managed_project", "list_optouts", { projectKey });
  }
};
const toolClients = {
  async create(name, scopes) {
    return request("/api/auth/tools", {
      method: "POST",
      body: JSON.stringify({ name, scopes })
    });
  },
  async list() {
    return request("/api/auth/tools");
  },
  async remove(id) {
    await request(`/api/auth/tools/${id}`, { method: "DELETE" });
  }
};
export {
  auth,
  clearTokens,
  faceConsents,
  getAccessToken,
  getStoredUser,
  hasAccessRecord,
  managedProjects,
  oidc,
  optouts,
  profile,
  setStoredUser,
  setTokens,
  toolClients
};

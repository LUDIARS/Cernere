import { jsx } from "/vendor/jsx.js";
import { createContext, useContext, useState, useEffect, useCallback } from "/vendor/react.js";
import { auth as authApi, getStoredUser, getAccessToken, setTokens, setStoredUser } from "../lib/api.js";
import { usesDeviceSession } from "../lib/browser-token-store.js";
import { toAuthUser } from "../lib/me-user.js";
import { refreshBrowserAccessToken } from "../lib/browser-refresh.js";
import { wsClient } from "../lib/ws-client.js";
import { installAuthenticatedPageRecovery } from "../lib/browser-resume.js";
const AuthContext = createContext(null);
function AuthProvider({ children }) {
  const [user, setUser] = useState(getStoredUser);
  const [wsConnected, setWsConnected] = useState(false);
  useEffect(() => {
    if (user) return installAuthenticatedPageRecovery();
  }, [user?.id]);
  const [loading, setLoading] = useState(() => {
    const params = new URLSearchParams(window.location.search);
    const stored = getStoredUser();
    return !!(stored || params.get("accessToken") && params.get("refreshToken"));
  });
  useEffect(() => {
    const onStorage = (event) => {
      if (event.key === "user" || event.key === null) {
        const stored = getStoredUser();
        if (stored?.id !== user?.id) {
          wsClient.disconnect();
          window.location.reload();
        }
      }
    };
    window.addEventListener("storage", onStorage);
    return () => window.removeEventListener("storage", onStorage);
  }, [user?.id]);
  const connectWs = useCallback(async () => {
    if (wsClient.connected) return;
    let token = getAccessToken();
    if (!token && usesDeviceSession() && await refreshBrowserAccessToken()) token = getAccessToken();
    if (!token) return;
    try {
      await wsClient.connect(token);
      setWsConnected(true);
      console.log("[AuthContext] WS session connected");
    } catch (err) {
      console.warn("[AuthContext] WS connection failed:", err.message);
      setWsConnected(false);
    }
  }, []);
  useEffect(() => {
    if (user) {
      connectWs();
    } else {
      wsClient.disconnect();
      setWsConnected(false);
    }
  }, [user, connectWs]);
  useEffect(() => {
    const params = new URLSearchParams(window.location.search);
    const accessToken = params.get("accessToken");
    const refreshToken = params.get("refreshToken");
    const authError = params.get("authError");
    const linked = params.get("linked");
    const linkError = params.get("linkError");
    if (authError) {
      console.error("[AuthContext] OAuth error:", authError);
      window.history.replaceState({}, "", window.location.pathname);
    }
    if (linkError) {
      console.error("[AuthContext] Account link failed:", linkError);
      window.history.replaceState({}, "", window.location.pathname);
    }
    if (linked) {
      console.info("[AuthContext] Account linked:", linked);
      window.history.replaceState({}, "", window.location.pathname);
    }
    if (accessToken && refreshToken) {
      setTokens(accessToken, refreshToken);
      window.history.replaceState({}, "", window.location.pathname);
    }
    const stored = getStoredUser();
    if (stored || accessToken && refreshToken) {
      authApi.me().then((me) => {
        const u = toAuthUser(me);
        setUser(u);
        setStoredUser(u);
      }).catch(() => setUser(null)).finally(() => setLoading(false));
    }
  }, []);
  const logout = useCallback(async () => {
    await authApi.logout();
    wsClient.disconnect();
    setWsConnected(false);
    setUser(null);
  }, []);
  return jsx(
    AuthContext.Provider,
    {
      value: {
        user,
        loading,
        wsConnected,
        logout
      },
      children
    }
  );
}
function useAuth() {
  const ctx = useContext(AuthContext);
  if (!ctx) throw new Error("useAuth must be used within AuthProvider");
  return ctx;
}
export {
  AuthProvider,
  useAuth
};

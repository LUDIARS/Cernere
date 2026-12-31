let deviceAccessToken = null;
const KIND_KEY = "cernere_session_kind";
function usesDeviceSession() {
  return localStorage.getItem(KIND_KEY) === "device";
}
function getAccessToken() {
  return usesDeviceSession() ? deviceAccessToken : localStorage.getItem("accessToken");
}
function getRefreshToken() {
  return usesDeviceSession() ? null : localStorage.getItem("refreshToken");
}
function setTokens(access, refresh) {
  if (!refresh) {
    deviceAccessToken = access;
    localStorage.setItem(KIND_KEY, "device");
    localStorage.removeItem("accessToken");
    localStorage.removeItem("refreshToken");
  } else {
    deviceAccessToken = null;
    localStorage.setItem(KIND_KEY, "legacy");
    localStorage.setItem("accessToken", access);
    localStorage.setItem("refreshToken", refresh);
  }
}
function clearTokens() {
  deviceAccessToken = null;
  localStorage.removeItem(KIND_KEY);
  localStorage.removeItem("accessToken");
  localStorage.removeItem("refreshToken");
  localStorage.removeItem("user");
  sessionStorage.removeItem("cernere_rotation_id");
}
export {
  clearTokens,
  getAccessToken,
  getRefreshToken,
  setTokens,
  usesDeviceSession
};

const API_BASE = "";
class VenueApiError extends Error {
  constructor(message, status) {
    super(message);
    this.status = status;
  }
  status;
}
async function readJson(res) {
  const data = await res.json().catch(() => ({}));
  if (!res.ok) throw new VenueApiError(data.error ?? "会場の確認に失敗しました", res.status);
  return data;
}
function kioskSessionUrl(lanUrl) {
  const base = lanUrl.endsWith("/") ? lanUrl : `${lanUrl}/`;
  return new URL("api/venue-registration/sessions", base).toString();
}
const venueRegistrationApi = {
  async start() {
    const res = await fetch(`${API_BASE}/api/auth/venue-registration/start`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: "{}",
      credentials: "include"
    });
    return readJson(res);
  },
  async status(challengeId) {
    const query = new URLSearchParams({ challengeId }).toString();
    const res = await fetch(`${API_BASE}/api/auth/venue-registration/status?${query}`, { credentials: "include" });
    return (await readJson(res)).state;
  },
  /** 届いたら true。会場の外 (LAN に届かない)・Os の拒否はどちらも false。 */
  async sendToKiosk(kiosk, nonce, timeoutMs = 5e3) {
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), timeoutMs);
    try {
      const res = await fetch(kioskSessionUrl(kiosk.lanUrl), {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ nonce }),
        credentials: "omit",
        signal: controller.signal
      });
      return res.ok;
    } catch {
      return false;
    } finally {
      clearTimeout(timer);
    }
  }
};
export {
  VenueApiError,
  kioskSessionUrl,
  venueRegistrationApi
};

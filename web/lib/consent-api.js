import { getAccessToken } from "./browser-token-store.js";
import { wsClient } from "./ws-client.js";
const API_BASE = "";
class ConsentApiError extends Error {
  constructor(message, code, status, fieldErrors) {
    super(message);
    this.code = code;
    this.status = status;
    this.fieldErrors = fieldErrors;
    this.name = "ConsentApiError";
  }
  code;
  status;
  fieldErrors;
}
async function call(path, init = {}) {
  const token = getAccessToken();
  const res = await fetch(`${API_BASE}${path}`, {
    ...init,
    credentials: "include",
    headers: {
      "Content-Type": "application/json",
      ...token ? { Authorization: `Bearer ${token}` } : {}
    }
  });
  const data = await res.json().catch(() => ({}));
  if (!res.ok) throw new ConsentApiError(data.error ?? "Request failed", data.code, res.status, data.fieldErrors);
  return data;
}
const consentTicketApi = {
  get(ticket) {
    return call(`/api/consent/ticket?ticket=${encodeURIComponent(ticket)}`);
  },
  /** 権限の判断と入力値を 1 回で送る。入力の誤りは ConsentApiError (code: signup_fields_invalid, fieldErrors)。 */
  decide(ticket, decision, recommended, fields) {
    return call("/api/consent/decide", { method: "POST", body: JSON.stringify({ ticket, decision, recommended, fields }) });
  }
};
const serviceConsents = {
  list() {
    return wsClient.sendCommand("consent", "list");
  },
  /**
   * 推奨の許可と入力値を変える。ws-client が action proof (consent.decide) を取る。
   * 入力の誤りは { fieldErrors } が返り、何も保存されない。
   */
  decide(item, recommended, fields) {
    return wsClient.sendCommand("consent", "decide", {
      subjectKind: item.subjectKind,
      subjectKey: item.subjectKey,
      recommended,
      ...fields ? { fields } : {}
    });
  },
  /** 同意を取り消す (= そのサービスの利用停止)。 */
  revoke(item) {
    return wsClient.sendCommand("consent", "revoke", {
      subjectKind: item.subjectKind,
      subjectKey: item.subjectKey
    });
  }
};
function deliverConsentOutcome(outcome) {
  if (outcome.kind === "redirect") {
    window.location.href = outcome.url;
    return true;
  }
  const receiver = window.parent !== window ? window.parent : window.opener;
  if (outcome.kind === "post_message" && receiver) {
    receiver.postMessage(outcome.message, outcome.origin);
    if (window.parent === window) window.close();
    return true;
  }
  return false;
}
export {
  ConsentApiError,
  consentTicketApi,
  deliverConsentOutcome,
  serviceConsents
};

import { jsx, jsxs } from "/vendor/jsx.js";
import { useEffect, useState } from "/vendor/react.js";
import { ApproveRequestPanel } from "../../components/federation/ApproveRequestPanel.js";
import { bodyTextStyle, messageStyle, pageStyle } from "../../components/security/panel-styles.js";
import { useAuth } from "../../contexts/AuthContext.js";
import { federationApprover, federationErrorMessage, readJoinToken } from "../../lib/federation-api.js";
const PENDING_KEY = "cernere.federation.approveToken";
let captured = null;
let claimed = null;
function takeToken() {
  if (!captured) captured = { token: readPendingToken() };
  return captured.token;
}
function readPendingToken() {
  const fromUrl = window.location.hash ? readJoinToken(window.location.href) : null;
  if (fromUrl) {
    window.history.replaceState(null, "", window.location.pathname);
    return fromUrl;
  }
  try {
    const stored = sessionStorage.getItem(PENDING_KEY);
    sessionStorage.removeItem(PENDING_KEY);
    return stored;
  } catch {
    return null;
  }
}
function ApprovePage() {
  const { user, loading } = useAuth();
  const [view, setView] = useState(null);
  const [error, setError] = useState("");
  useEffect(() => {
    if (loading) return;
    const token = takeToken();
    if (!user) {
      if (token) {
        try {
          sessionStorage.setItem(PENDING_KEY, token);
        } catch {
        }
      }
      window.location.assign(`/login?${new URLSearchParams({ redirect: "/federate/approve" }).toString()}`);
      return;
    }
    if (!token) {
      setError("QR の情報が見つかりません。新しい端末でもう一度 QR を出し、読み直してください。");
      return;
    }
    claimed ??= federationApprover.claim(token);
    claimed.then(setView).catch((e) => setError(federationErrorMessage(e)));
  }, [user, loading]);
  return jsxs("main", { style: pageStyle, children: [
    jsx("h1", { style: { fontSize: "1.4rem", fontWeight: 700 }, children: "端末を追加する" }),
    error && jsx("div", { role: "alert", style: messageStyle(true), children: error }),
    !view && !error && jsx("p", { style: bodyTextStyle, children: "読み込んでいます…" }),
    view && jsx(ApproveRequestPanel, { view, onChange: setView }),
    view && (view.state === "approved" || view.state === "completed") && jsx("p", { style: bodyTextStyle, children: jsx("a", { href: "/settings/federation", children: "アカウントの連携を見る" }) })
  ] });
}
export {
  ApprovePage
};

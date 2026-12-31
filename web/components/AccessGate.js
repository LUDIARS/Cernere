import { Fragment, jsx } from "/vendor/jsx.js";
import { useEffect, useState } from "/vendor/react.js";
import { Navigate, useLocation } from "/vendor/router.js";
import { useAuth } from "../contexts/AuthContext.js";
import { userAccess } from "../lib/user-access-api.js";
const ALLOWED_WHILE_PENDING = ["/access", "/profile", "/security", "/devices"];
function AccessGate({ children }) {
  const { wsConnected } = useAuth();
  const location = useLocation();
  const [status, setStatus] = useState(null);
  useEffect(() => {
    if (!wsConnected) return;
    userAccess.status().then((s) => setStatus(s.status)).catch(() => setStatus(null));
  }, [wsConnected, location.pathname]);
  if (status && status !== "active" && !ALLOWED_WHILE_PENDING.includes(location.pathname)) {
    return jsx(Navigate, { to: "/access", replace: true });
  }
  return jsx(Fragment, { children });
}
export {
  AccessGate
};

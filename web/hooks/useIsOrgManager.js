import { useEffect, useState } from "/vendor/react.js";
import { wsClient } from "../lib/ws-client.js";
import { isOrgManagerRole } from "../components/nav-items.js";
function useIsOrgManager(enabled) {
  const [manager, setManager] = useState(false);
  useEffect(() => {
    if (!enabled) return;
    let alive = true;
    wsClient.sendCommand("organization", "list").then((orgs) => {
      if (alive) setManager(orgs.some((org) => isOrgManagerRole(org.myRole)));
    }).catch(() => {
      if (alive) setManager(false);
    });
    return () => {
      alive = false;
    };
  }, [enabled]);
  return manager;
}
export {
  useIsOrgManager
};

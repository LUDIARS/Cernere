import { useCallback, useEffect, useState } from "/vendor/react.js";
import { runVenueCheck } from "../../lib/venue-check.js";
import { venueRegistrationApi } from "../../lib/venue-registration-api.js";
const sleep = (ms) => new Promise((resolve) => {
  setTimeout(resolve, ms);
});
function useVenueCheck(enabled = true) {
  const [state, setState] = useState({ phase: "starting", challengeId: null });
  const [round, setRound] = useState(0);
  useEffect(() => {
    if (!enabled) return;
    let cancelled = false;
    void runVenueCheck({
      start: () => venueRegistrationApi.start(),
      sendToKiosk: (kiosk, nonce) => venueRegistrationApi.sendToKiosk(kiosk, nonce),
      status: (challengeId) => venueRegistrationApi.status(challengeId),
      sleep,
      now: () => Date.now()
    }, setState, () => cancelled);
    return () => {
      cancelled = true;
    };
  }, [round, enabled]);
  const retry = useCallback(() => setRound((n) => n + 1), []);
  return { state, retry };
}
export {
  useVenueCheck
};

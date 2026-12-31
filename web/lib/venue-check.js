const VENUE_POLL_INTERVAL_MS = 2e3;
function phaseAfterSend(delivered) {
  return delivered.some(Boolean) ? "checking" : "unreachable";
}
function phaseAfterStatus(status, current) {
  if (status === "verified") return "verified";
  if (status === "expired") return "expired";
  return current;
}
function venueChallengeForSignup(state) {
  return state.phase === "verified" && state.challengeId ? state.challengeId : void 0;
}
function isVenueCheckFinal(phase) {
  return phase === "verified" || phase === "expired" || phase === "unavailable";
}
async function runVenueCheck(deps, onUpdate, isCancelled) {
  let state = { phase: "starting", challengeId: null };
  const update = (next) => {
    state = next;
    if (!isCancelled()) onUpdate(next);
  };
  update(state);
  let started;
  try {
    started = await deps.start();
  } catch {
    update({ phase: "unavailable", challengeId: null });
    return state;
  }
  if (isCancelled()) return state;
  const delivered = await Promise.all(started.kiosks.map((kiosk) => deps.sendToKiosk(kiosk, started.nonce)));
  update({ phase: phaseAfterSend(delivered), challengeId: started.challengeId });
  const deadline = Date.parse(started.expiresAt);
  while (!isCancelled()) {
    if (Number.isFinite(deadline) && deps.now() >= deadline) {
      update({ ...state, phase: "expired" });
      break;
    }
    let status;
    try {
      status = await deps.status(started.challengeId);
    } catch {
      await deps.sleep(VENUE_POLL_INTERVAL_MS);
      continue;
    }
    const phase = phaseAfterStatus(status, state.phase);
    if (phase !== state.phase) update({ ...state, phase });
    if (isVenueCheckFinal(phase)) break;
    await deps.sleep(VENUE_POLL_INTERVAL_MS);
  }
  return state;
}
export {
  VENUE_POLL_INTERVAL_MS,
  isVenueCheckFinal,
  phaseAfterSend,
  phaseAfterStatus,
  runVenueCheck,
  venueChallengeForSignup
};

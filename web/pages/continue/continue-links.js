import { safeReturnPath } from "../onboarding/onboarding-return.js";
const CROSS_DEVICE_PARAM = "cross_device";
function continueMenuUrl(returnTo, loginPath) {
  const params = new URLSearchParams({ return: safeReturnPath(returnTo), login: safeReturnPath(loginPath) });
  return `/continue?${params.toString()}`;
}
function crossDeviceLoginUrl(loginPath) {
  const url = new URL(safeReturnPath(loginPath), window.location.origin);
  url.searchParams.set(CROSS_DEVICE_PARAM, "1");
  return url.pathname + url.search;
}
function federateJoinUrl(returnTo) {
  return `/federate/join?${new URLSearchParams({ return: safeReturnPath(returnTo) }).toString()}`;
}
function wantsCrossDevice(search) {
  return new URLSearchParams(search).get(CROSS_DEVICE_PARAM) === "1";
}
export {
  CROSS_DEVICE_PARAM,
  continueMenuUrl,
  crossDeviceLoginUrl,
  federateJoinUrl,
  wantsCrossDevice
};

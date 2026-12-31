import { resolveSelfRedirectTarget } from "./composite-auth-handoff.js";
import { hasRegisteredPasskeyCookie } from "./login-cookie.js";
import { isDeviceEnrollmentDismissed } from "./device-enrollment-preference.js";
const PASSKEY_ENROLLMENT_PATH = "/passkeys/register";
function skipDeviceEnrollmentUrl(returnTo, origin = window.location.origin) {
  const target = new URL(resolveSelfRedirectTarget(returnTo, origin), origin);
  if (target.pathname === "/composite/login" || target.pathname === "/login") {
    target.searchParams.set("device_add_skipped", "1");
  }
  return `${target.pathname}${target.search}${target.hash}`;
}
function passkeyEnrollmentUrl(returnTo, origin = window.location.origin) {
  return `${PASSKEY_ENROLLMENT_PATH}?${new URLSearchParams({ return: resolveSelfRedirectTarget(returnTo, origin) })}`;
}
function shouldOfferPcEnrollment(attachment, mobile, returnTo, origin = window.location.origin, requested = false) {
  return !mobile && (requested || attachment === "cross-platform") && !hasRegisteredPasskeyCookie() && !isDeviceEnrollmentDismissed() && new URL(resolveSelfRedirectTarget(returnTo, origin), origin).pathname !== PASSKEY_ENROLLMENT_PATH;
}
export {
  PASSKEY_ENROLLMENT_PATH,
  passkeyEnrollmentUrl,
  shouldOfferPcEnrollment,
  skipDeviceEnrollmentUrl
};

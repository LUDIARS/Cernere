function isDeviceEnrollmentDismissed() {
  try {
    return document.cookie.split(";").some((part) => part.trim() === "cernere_hide_device_enrollment=1");
  } catch {
    return false;
  }
}
function setDeviceEnrollmentDismissed(dismissed) {
  try {
    document.cookie = `cernere_hide_device_enrollment=${dismissed ? "1" : ""}; Path=/; Max-Age=${dismissed ? 31536e3 : 0}; SameSite=Lax${window.location.protocol === "https:" ? "; Secure" : ""}`;
  } catch {
  }
}
export {
  isDeviceEnrollmentDismissed,
  setDeviceEnrollmentDismissed
};

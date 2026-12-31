function hasRegisteredPasskeyCookie() {
  try {
    return document.cookie.split(";").some((part) => {
      return part.trim() === "cernere_passkey_registered=1";
    });
  } catch {
    return false;
  }
}
function rememberRegisteredPasskeyCookie() {
  try {
    document.cookie = `cernere_passkey_registered=1; Path=/; Max-Age=31536000; SameSite=Lax${window.location.protocol === "https:" ? "; Secure" : ""}`;
  } catch {
  }
}
export {
  hasRegisteredPasskeyCookie,
  rememberRegisteredPasskeyCookie
};

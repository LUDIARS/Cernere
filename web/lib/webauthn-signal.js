function toBase64Url(text) {
  const bytes = new TextEncoder().encode(text);
  let binary = "";
  for (const b of bytes) binary += String.fromCharCode(b);
  return btoa(binary).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}
async function signalCurrentUserName(userId, name) {
  const api = globalThis.PublicKeyCredential;
  if (!api?.signalCurrentUserDetails) return;
  try {
    await api.signalCurrentUserDetails({ rpId: window.location.hostname, userId: toBase64Url(userId), name, displayName: name });
  } catch {
  }
}
export {
  signalCurrentUserName
};

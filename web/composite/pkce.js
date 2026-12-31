function base64url(bytes) {
  return btoa(String.fromCharCode(...bytes)).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}
async function createCompositePkce() {
  const codeVerifier = base64url(crypto.getRandomValues(new Uint8Array(32)));
  const digest = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(codeVerifier));
  return { codeVerifier, codeChallenge: base64url(new Uint8Array(digest)), state: base64url(crypto.getRandomValues(new Uint8Array(32))) };
}
function compositeLoginUrl(cernereUrl, request) {
  if (!request.clientId || !/^[A-Za-z0-9_-]{43}$/.test(request.codeChallenge) || !/^[A-Za-z0-9_-]{32,512}$/.test(request.state)) throw new Error("Composite project, PKCE challenge and state are required");
  const url = new URL("/composite/login", cernereUrl);
  url.searchParams.set("client_id", request.clientId);
  url.searchParams.set("code_challenge", request.codeChallenge);
  url.searchParams.set("state", request.state);
  return url;
}
export {
  compositeLoginUrl,
  createCompositePkce
};

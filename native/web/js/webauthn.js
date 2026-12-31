// パスキーの登録と確認。サーバの JSON (値は base64url) と、ブラウザの navigator.credentials の間をつなぐ。
// Domain: web-frontend

import { call } from "./session.js";

/** 失敗。name はブラウザの例外と同じ (取り消しは NotAllowedError) なので、呼ぶ側は name で見分ける。 */
export class WebAuthnError extends Error {
  constructor(message, cause) {
    super(message, { cause });
    this.name = cause.name;
  }
}

const encode = (buffer) => btoa(Array.from(new Uint8Array(buffer), (byte) => String.fromCharCode(byte)).join(""))
  .replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
const decode = (text) => Uint8Array.from(atob(text.replace(/-/g, "+").replace(/_/g, "/")), (letter) => letter.charCodeAt(0)).buffer;
const descriptor = (item) => ({ ...item, id: decode(item.id) });

export const browserSupportsWebAuthn = () => typeof globalThis.PublicKeyCredential === "function";

let running = null;

/** 開くのは同時に 1 つ。新しく始めたら、前のものは取り消す。 */
async function ceremony(explain, unfinished, open) {
  if (!browserSupportsWebAuthn()) throw new Error("WebAuthn is not supported in this browser");
  running?.abort(Object.assign(new Error("Cancelling existing WebAuthn API call for new one"), { name: "AbortError" }));
  running = new AbortController();
  try {
    const credential = await open(running.signal);
    if (!credential) throw new Error(unfinished);
    return credential;
  } catch (error) {
    const message = explain[error.name];
    throw message ? new WebAuthnError(message, error) : error;
  }
}

const envelope = (credential, response) => ({
  id: credential.id,
  rawId: encode(credential.rawId),
  response,
  type: credential.type,
  clientExtensionResults: credential.getClientExtensionResults(),
  authenticatorAttachment: credential.authenticatorAttachment ?? undefined,
});

const wrongDomain = (rpId) => `The RP ID "${rpId}" is invalid for this domain`;

export async function startAuthentication({ optionsJSON }) {
  const allowed = optionsJSON.allowCredentials;
  const publicKey = {
    ...optionsJSON,
    challenge: decode(optionsJSON.challenge),
    // 空の一覧は渡さない。渡すと、端末にあるパスキーを選べないブラウザがある。
    allowCredentials: allowed?.length ? allowed.map(descriptor) : undefined,
  };
  const credential = await ceremony({
    AbortError: "Authentication ceremony was sent an abort signal",
    SecurityError: wrongDomain(optionsJSON.rpId),
    UnknownError: "The authenticator was unable to process the specified options, or could not create a new assertion signature",
  }, "Authentication was not completed", (signal) => navigator.credentials.get({ publicKey, signal }));
  const { authenticatorData, clientDataJSON, signature, userHandle } = credential.response;
  return envelope(credential, {
    authenticatorData: encode(authenticatorData),
    clientDataJSON: encode(clientDataJSON),
    signature: encode(signature),
    userHandle: userHandle ? encode(userHandle) : undefined,
  });
}

export async function startRegistration({ optionsJSON }) {
  const publicKey = {
    ...optionsJSON,
    challenge: decode(optionsJSON.challenge),
    user: { ...optionsJSON.user, id: decode(optionsJSON.user.id) },
    excludeCredentials: optionsJSON.excludeCredentials?.map(descriptor),
  };
  const credential = await ceremony({
    AbortError: "Registration ceremony was sent an abort signal",
    ConstraintError: "No available authenticator supports the required passkey settings",
    InvalidStateError: "The authenticator was previously registered",
    NotSupportedError: "No available authenticator supported any of the specified pubKeyCredParams algorithms",
    SecurityError: wrongDomain(optionsJSON.rp.id),
    UnknownError: "The authenticator was unable to process the specified options, or could not create a new credential",
  }, "Registration was not completed", (signal) => navigator.credentials.create({ publicKey, signal }));
  const { response } = credential;
  return envelope(credential, {
    attestationObject: encode(response.attestationObject),
    clientDataJSON: encode(response.clientDataJSON),
    transports: response.getTransports?.(),
  });
}

/** 閉じただけか、使えるパスキーが無かった。壊れたのではないので、もう一度押してもらう。 */
export const wasCancelled = (error) => error?.name === "NotAllowedError" || error?.name === "AbortError";

/** 大事な操作の前に、もう一度パスキーで確かめる。返すのは、その操作 1 回だけに使える証明。 */
export async function prove(action, resource) {
  const begun = await call("/api/auth/action/begin", { action, resource });
  const response = await startAuthentication({ optionsJSON: begun.options });
  return (await call("/api/auth/action/finish", { ceremonyId: begun.ceremonyId, response })).proof;
}

/** 名前を後から入れたとき、認証器の一覧に出る仮の名前も直す (対応するブラウザだけ)。 */
export async function showNameInAuthenticator(userId, name) {
  const handle = encode(new TextEncoder().encode(userId));
  await globalThis.PublicKeyCredential?.signalCurrentUserDetails?.({ rpId: location.hostname, userId: handle, name, displayName: name }).catch(() => {});
}

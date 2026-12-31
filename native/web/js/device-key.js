// サービスごとの端末の登録。署名の鍵は取り出せない形で、このブラウザの IndexedDB にだけ置く。
// Domain: web-frontend

const base64url = (bytes) => btoa(String.fromCharCode(...new Uint8Array(bytes))).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");

export async function newDeviceKey() {
  const { privateKey, publicKey } = await crypto.subtle.generateKey({ name: "ECDSA", namedCurve: "P-256" }, false, ["sign", "verify"]);
  return { key: privateKey, publicKey: base64url(await crypto.subtle.exportKey("spki", publicKey)) };
}

const done = (request) => new Promise((resolve, reject) => {
  request.onsuccess = () => resolve(request.result);
  request.onerror = () => reject(request.error);
});

async function inStore(mode, use) {
  const opening = indexedDB.open("cernere-device-proofs", 1);
  opening.onupgradeneeded = () => opening.result.createObjectStore("devices");
  const db = await done(opening);
  try {
    return await done(use(db.transaction("devices", mode).objectStore("devices")));
  } finally {
    db.close();
  }
}
/** 覚えた登録 ({deviceId, key})。無ければ undefined。 */
export const savedDevice = (service) => inStore("readonly", (store) => store.get(service));
export const saveDevice = (service, device) => inStore("readwrite", (store) => store.put(device, service));

export async function signWithDevice({ key }, challenge) {
  if (!/^[A-Za-z0-9_-]{43}$/.test(challenge)) throw new Error("端末確認の要求が無効です");
  return base64url(await crypto.subtle.sign({ name: "ECDSA", hash: "SHA-256" }, key, new TextEncoder().encode(challenge)));
}

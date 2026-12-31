// ログイン状態。置き場所と名前は前の版と同じなので、ログインしている人は、そのまま使える。
// 端末でログインを保つとき (device) は、更新の鍵は HttpOnly の cookie にだけあり、ここからは読めない。access token は、この文書の中だけに持つ。
// Domain: web-frontend

const KIND = "cernere_session_kind", ROTATION = "cernere_rotation_id", PASSKEY_USED = "cernere_passkey_registered";
const TIMEOUT_MS = 10_000, CONFLICT_WAIT_MS = 500;
let deviceToken = null;

const onDevice = () => localStorage.getItem(KIND) === "device";
export const accessToken = () => onDevice() ? deviceToken : localStorage.getItem("accessToken");
const canRefresh = () => onDevice() || !!localStorage.getItem("refreshToken");
const sleep = (ms) => new Promise((resolve) => { setTimeout(resolve, ms); });

/** 覚えているログインの人。まだ有効かは、サーバに聞くまで分からない。 */
export function storedUser() {
  try { return JSON.parse(localStorage.getItem("user")); } catch { return null; }
}

function keepTokens(access, refresh) {
  if (refresh) {
    deviceToken = null;
    localStorage.setItem(KIND, "legacy");
    localStorage.setItem("accessToken", access);
    localStorage.setItem("refreshToken", refresh);
    return;
  }
  deviceToken = access;
  localStorage.setItem(KIND, "device");
  localStorage.removeItem("accessToken");
  localStorage.removeItem("refreshToken");
}

/** ログイン・登録・回復の応答を覚える。 */
export function keepSession({ accessToken: access, refreshToken, user }) {
  keepTokens(access, refreshToken);
  localStorage.setItem("user", JSON.stringify({ id: user.id, name: user.displayName ?? "", email: user.email ?? "", role: user.role }));
}

export function forgetSession() {
  deviceToken = null;
  for (const key of [KIND, "accessToken", "refreshToken", "user"]) localStorage.removeItem(key);
  sessionStorage.removeItem(ROTATION);
}

const post = (path, body, headers = {}) => fetch(path, {
  method: "POST", credentials: "same-origin", headers: { "Content-Type": "application/json", ...headers }, body: JSON.stringify(body), signal: AbortSignal.timeout(TIMEOUT_MS),
});

async function refreshDevice() {
  // 応答を受け取れなかったときに同じ番号で出し直せるよう、済むまで覚えておく。
  const rotation = sessionStorage.getItem(ROTATION) ?? crypto.randomUUID();
  sessionStorage.setItem(ROTATION, rotation);
  const ask = () => post("/api/auth/device/session", {}, { "X-Cernere-Rotation-Id": rotation });
  let response = await ask();
  if (response.status === 409) {
    await sleep(CONFLICT_WAIT_MS);
    response = await ask();
  }
  if (!response.ok) {
    if (response.status === 401) forgetSession();
    return false;
  }
  keepTokens((await response.json()).accessToken, "");
  sessionStorage.removeItem(ROTATION);
  return true;
}

async function refreshTokens() {
  const refreshToken = localStorage.getItem("refreshToken");
  if (!refreshToken) return false;
  const response = await post("/api/auth/refresh", { refreshToken });
  if (response.ok) {
    const data = await response.json();
    keepTokens(data.accessToken, data.refreshToken);
    return true;
  }
  // 別の画面が同じ鍵を先に使った。保存し直されるのを少し待ち、替わっていればそれを使う。
  if (response.status === 409) await sleep(CONFLICT_WAIT_MS);
  const latest = localStorage.getItem("refreshToken");
  if (latest && latest !== refreshToken) return true;
  if (response.status === 401) forgetSession();
  return false;
}

let refreshing = null;
/** 1 つのブラウザで同時に 1 回だけ更新する。通信の失敗では、ログインを捨てない。 */
export function refreshSession() {
  const run = () => (onDevice() ? refreshDevice() : refreshTokens()).catch(() => false);
  refreshing ??= Promise.resolve(navigator.locks ? navigator.locks.request("cernere-session-refresh", run) : run()).finally(() => { refreshing = null; });
  return refreshing;
}

/** ログインしていれば、その人として送る。期限が切れていれば、更新して 1 回だけ送り直す。 */
export async function send(path, init = {}) {
  if (!accessToken() && canRefresh()) await refreshSession();
  const once = () => {
    const token = accessToken();
    return fetch(path, { credentials: "same-origin", ...init, headers: { ...init.headers, ...(token ? { Authorization: `Bearer ${token}` } : {}) } });
  };
  const response = await once();
  return response.status === 401 && canRefresh() && await refreshSession() ? once() : response;
}

/** JSON を送り、JSON を受け取る。失敗は、画面に出す文の例外 (status・code・data つき)。guest ならログインを付けない。 */
export async function call(path, body = {}, { proof, guest = false, signal } = {}) {
  const init = { method: "POST", headers: { "Content-Type": "application/json", ...(proof ? { "X-Cernere-Action-Proof": proof } : {}) }, body: JSON.stringify(body), signal };
  const response = await (guest ? fetch(path, { credentials: "same-origin", ...init }) : send(path, init));
  const data = await response.json().catch(() => ({}));
  if (response.ok) return data;
  throw Object.assign(new Error(typeof data.error === "string" ? data.error : "操作に失敗しました。もう一度お試しください。"), { status: response.status, code: data.code, data });
}

/** ログアウト。サーバに届かなくても、この端末の鍵は捨てる。 */
export async function signOut() {
  const device = onDevice(), refreshToken = localStorage.getItem("refreshToken");
  await post(device ? "/api/auth/device/logout" : "/api/auth/logout", device ? {} : { refreshToken }).catch(() => {});
  forgetSession();
}

/** このブラウザでパスキーを使った印。ログインの画面が見せるボタンを選ぶだけで、認証には使わない。 */
export function rememberPasskey() {
  document.cookie = `${PASSKEY_USED}=1; Path=/; Max-Age=31536000; SameSite=Lax${location.protocol === "https:" ? "; Secure" : ""}`;
}

/** Cernere の中のアドレスだけを返す。ほかは "/" (よそへ飛ばす入口にしない)。 */
export function localAddress(value) {
  if (!value?.startsWith("/")) return "/";
  try {
    const target = new URL(value, location.origin);
    return target.origin === location.origin ? target.pathname + target.search + target.hash : "/";
  } catch {
    return "/";
  }
}
export const loginAddress = (back) => `/login?${new URLSearchParams({ redirect: back })}`;

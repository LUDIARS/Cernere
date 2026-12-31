// ログインしてから使う画面。中身の HTML はサーバが作り、ここは、取ってきて置き、フォームを送るだけ。
// Domain: web-frontend
import * as concordia from "./concordia.js";
import * as devices from "./devices.js";
import { localTime, make } from "./page.js";
import { forgetSession, loginAddress, send, signOut, storedUser } from "./session.js";
import { prove, showNameInAuthenticator, wasCancelled } from "./webauthn.js";

const here = () => location.pathname + location.search;
const screen = () => document.getElementById("screen");
const unreachable = "つながりませんでした。通信を確かめて、もう一度お試しください。";
let latest = 0;

function notice(message) {
  const main = screen().querySelector("main");
  main.querySelector(".notice")?.remove();
  const place = make("p", { className: "notice bad", textContent: message });
  place.setAttribute("role", "alert");
  const title = main.querySelector("h1");
  if (title) title.after(place);
  else main.prepend(place);
  place.scrollIntoView({ block: "nearest" });
}

/** 中身を取る。本人確認が要る操作なら、パスキーで確かめてから同じものを送り直す。 */
async function ask(address, form) {
  const request = (proof) => send(`/screen${address}`, {
    method: "POST",
    headers: { "Content-Type": "application/x-www-form-urlencoded", ...(proof ? { "X-Cernere-Action-Proof": proof } : {}) },
    body: form ?? "",
  });
  const response = await request();
  if (response.status !== 428) return response;
  const { action, resource } = await response.json();
  return request(await prove(action, resource));
}

/** 確認の結果を、元のサービスへ渡す。渡す相手が無ければ、済んだことだけを見せる。 */
function deliver({ outcome, message }) {
  const receiver = window.parent !== window ? window.parent : window.opener;
  if (outcome.kind === "redirect") {
    location.href = outcome.url;
  } else if (outcome.kind === "post_message" && receiver) {
    receiver.postMessage(outcome.message, outcome.origin);
    if (window.parent === window) window.close();
  } else {
    screen().querySelector("main").replaceChildren(make("h1", { textContent: document.title.replace(" - Cernere", "") }), make("p", { className: "notice good", textContent: message }));
  }
}

async function open(address, form) {
  const turn = ++latest;
  const response = await ask(address, form);
  if (turn !== latest) return; // もっと後の操作が始まっている
  if (response.status === 401) {
    location.replace(loginAddress(address));
    return;
  }
  if (response.headers.get("Content-Type")?.startsWith("application/json")) {
    const result = await response.json();
    if (result.outcome) deliver(result);
    else if (result.go) await go(result.go);
    else if (result.signedOut) {
      forgetSession();
      location.replace("/login");
    } else if (result.reload) await open(address);
    else notice(result.error ?? unreachable);
    return;
  }
  if (response.status === 404 && !response.headers.get("Content-Type")?.startsWith("text/html")) {
    location.assign(address); // ここで開く画面ではない
    return;
  }
  if (address !== here()) history.pushState(null, "", address);
  put(await response.text());
}

/** Cernere の画面なら、この文書のまま開く。 */
async function go(target) {
  const url = new URL(target, location.origin);
  // ほかのサービスの中で開いているときは、その画面を埋め込んでよいかをブラウザに確かめさせる。
  if (url.origin !== location.origin || window.self !== window.top) {
    location.href = url.href;
    return;
  }
  await open(url.pathname + url.search);
  scrollTo(0, 0);
}

function put(source) {
  const next = new DOMParser().parseFromString(source, "text/html").getElementById("screen");
  screen().replaceWith(next);
  document.title = `${next.dataset.title} - Cernere`;
  for (const time of next.querySelectorAll("time[datetime]")) time.textContent = localTime(time.dateTime);
  for (const form of next.querySelectorAll("form")) fit(form);
  next.querySelector(".notice, .secret")?.scrollIntoView({ block: "nearest" });
  devices.attach(next, { reload: () => open(here()), notice });
  const approval = next.querySelector("[data-concordia]");
  if (approval) concordia.attach(approval);
  next.querySelector("form[data-now]")?.requestSubmit();
}

/** 答えによって出し入れする欄と、1 つは選んでもらう欄。隠した欄は送らない。 */
function fit(form) {
  for (const field of form.querySelectorAll("[data-when]:not([data-when=''])")) {
    const shown = new FormData(form).get(field.dataset.when) === field.dataset.is;
    field.hidden = !shown;
    for (const input of field.querySelectorAll("input, select, textarea")) input.disabled = !shown;
  }
  for (const group of form.querySelectorAll("[data-choose-one]")) {
    const boxes = [...group.querySelectorAll("input[type=checkbox]")];
    boxes[0]?.setCustomValidity(boxes.some((box) => box.checked) ? "" : "1 つ以上選んでください。");
  }
}

/** 画面の操作 1 つ。閉じただけのパスキーの確認は、失敗として騒がない。 */
async function act(buttons, work) {
  for (const button of buttons) button.disabled = true;
  try {
    await work();
  } catch (error) {
    notice(wasCancelled(error) ? "確認が終わらなかったため、何も変えていません。" : error instanceof TypeError ? unreachable : error.message);
  } finally {
    for (const button of buttons) button.disabled = false;
  }
}

document.addEventListener("input", (event) => { if (event.target.form) fit(event.target.form); });

document.addEventListener("submit", (event) => {
  const { target: form, submitter } = event;
  if (!form.matches("form[data-form]")) return;
  event.preventDefault();
  if (submitter?.dataset.confirm && !confirm(submitter.dataset.confirm)) return;
  const values = new URLSearchParams(new FormData(form, submitter));
  if (form.matches("[data-now]")) values.set("do", "approve");
  void act(form.querySelectorAll("button"), async () => {
    await open(here(), values);
    const user = storedUser();
    if (user && values.get("do") === "name") await showNameInAuthenticator(user.id, values.get("displayName"));
  });
});

document.addEventListener("click", (event) => {
  const button = event.target.closest("button"), link = event.target.closest("#screen a[href]");
  if (link && !event.ctrlKey && !event.metaKey && !event.shiftKey && !link.target) {
    event.preventDefault();
    void act([], () => go(link.href));
  } else if (button?.matches("[data-sign-out]")) {
    void act([button], async () => {
      await signOut();
      location.replace("/login");
    });
  } else if (button?.matches("[data-sign-in-again]")) {
    void act([button], async () => {
      await signOut();
      location.replace(loginAddress(here()));
    });
  } else if (button?.matches("[data-copy]")) {
    void act([button], async () => {
      await navigator.clipboard.writeText(button.dataset.copy);
      button.textContent = "コピーしました";
    });
  }
});

const show = () => act([], () => open(here()));
window.addEventListener("popstate", show);
// 戻るボタンで、覚えてあった古い画面が出たとき。
window.addEventListener("pageshow", (event) => { if (event.persisted) void show(); });
// 別の窓で、ログインした人が替わったとき。
window.addEventListener("storage", (event) => {
  if ((event.key === "user" || event.key === null) && JSON.parse(event.oldValue ?? "null")?.id !== storedUser()?.id) location.reload();
});
void show();

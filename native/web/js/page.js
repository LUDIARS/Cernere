// どの画面でも使う小さな部品。
// Domain: web-frontend

// ほかのサービスの画面の中では、その端末の明るさに合わせ、背景を透かす。
const embedded = window.self !== window.top;
if (embedded || location.pathname.startsWith("/composite/")) document.documentElement.dataset.theme = "device";
if (embedded) document.documentElement.dataset.embedded = "true";

export const find = (selector, root = document) => root.querySelector(selector);

/** 要素を作る。props は属性ではなくプロパティ。 */
export function make(tag, props = {}, ...children) {
  const node = Object.assign(document.createElement(tag), props);
  node.append(...children);
  return node;
}

/** 失敗を、画面の [data-error] に出す。空なら消す。 */
export function showError(message) {
  const place = find("[data-error]");
  place.textContent = message;
  place.hidden = !message;
}

/** 押している間は、同じボタンをもう一度押せなくする。失敗は report へ。 */
export async function during(buttons, work, report = showError) {
  report("");
  for (const button of buttons) button.disabled = true;
  try {
    await work();
  } catch (error) {
    report(error.message);
  } finally {
    for (const button of buttons) button.disabled = false;
  }
}

export const localTime = (iso) => new Date(iso).toLocaleString("ja-JP", { dateStyle: "medium", timeStyle: "short" });

// ここまで来れば、続けて動く画面の script がボタンに動きを付けるので、押せるようにする。
for (const main of document.querySelectorAll("main[inert]")) main.inert = false;

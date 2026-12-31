// 外の認証から戻ったあと、結果を、開いた側の窓へ渡して閉じる。
// Domain: web-frontend
import { find } from "./page.js";
import { allowed, hand, policy } from "./service-target.js";

const params = new URLSearchParams(location.search), code = params.get("code"), origin = params.get("origin");
const status = find("[data-status]");
if (!code || !origin) status.textContent = "ログインの結果を受け取れませんでした。元の画面からやり直してください。";
else if (!allowed(origin, (await policy()).origins)) status.textContent = "許可されていない送信先のため、認証を中止しました。";
else if (!hand(origin, { type: "cernere:auth", authCode: code })) status.textContent = "元の画面が見つかりません。元の画面からやり直してください。";

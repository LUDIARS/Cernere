import { jsx, jsxs } from "/vendor/jsx.js";
import { bodyTextStyle } from "../../components/security/panel-styles.js";
const DEVICE_MENU_LABEL = "端末とログイン";
const DEVICE_SWITCH_HELP = [
  { title: "PC からスマホへ", steps: [
    `ログイン済みの PC で「${DEVICE_MENU_LABEL}」を開き、「別の端末を追加する」で QR を出します。`,
    "スマホのカメラで QR を読み、パスキーを作ります。",
    "スマホに出た 4 桁の番号を PC に入れて承認します。"
  ] },
  { title: "スマホから PC へ", usesPhoneLoginButton: true, steps: [
    "PC のこの画面で「スマホでログイン」を押します。",
    "PC に出た QR をスマホで読み、スマホのパスキーで確認します。",
    "ログイン後に出る案内から、PC にパスキーを登録します。"
  ] },
  { title: "PC を買い替えたとき", usesPhoneLoginButton: true, steps: [
    "古い PC が使えるうちに、「PC からスマホへ」の手順でスマホを追加します。",
    "新しい PC で「スマホから PC へ」の手順を行います。"
  ] },
  { title: "スマホを買い替えたとき", steps: [
    `ログイン済みの PC か古いスマホで「${DEVICE_MENU_LABEL}」を開き、「別の端末を追加する」で QR を出します。`,
    "新しいスマホで QR を読み、新しいスマホに出た 4 桁の番号を元の端末に入れて承認します。"
  ] },
  { title: "すべての端末をなくしたとき", steps: [
    "下の「アカウントを復旧する」へ進みます。",
    "保存しておいたリカバリー QR を読み込むと、24 時間後に復旧が完了します。"
  ] }
];
const topicTitleStyle = { fontWeight: 600, margin: "0.75rem 0 0.25rem" };
const stepsStyle = { margin: 0, paddingLeft: "1.25rem" };
function visibleHelpTopics(phoneLoginAvailable) {
  return DEVICE_SWITCH_HELP.filter((topic) => phoneLoginAvailable || !topic.usesPhoneLoginButton);
}
function LoginHelp({ phoneLoginAvailable = true }) {
  return jsxs("details", { style: { marginBottom: "1rem", fontSize: "0.8rem" }, children: [
    jsx("summary", { style: { width: "fit-content", marginLeft: "auto", cursor: "pointer", color: "var(--accent)" }, children: "ヘルプ" }),
    jsxs("div", { style: { ...bodyTextStyle, marginTop: "0.75rem" }, children: [
      jsx("p", { children: "はじめて使う場合は、新規アカウントを登録します。" }),
      jsx("p", { children: "すでにアカウントがある場合は、スマホのパスキーでログインできます。ログイン後、この端末を追加する案内が表示されます。" }),
      jsx("p", { children: "パスキーが使えない場合は、下の「アカウントを復旧する」へ進んでください。" }),
      jsx("p", { style: topicTitleStyle, children: "端末を切り替えるとき（QR）" }),
      jsx("p", { children: "QR は他の人に見せたり、写真を送ったりしないでください。" }),
      visibleHelpTopics(phoneLoginAvailable).map((topic) => jsxs("div", { children: [
        jsx("p", { style: topicTitleStyle, children: topic.title }),
        jsx("ol", { style: stepsStyle, children: topic.steps.map((step) => jsx("li", { children: step }, step)) })
      ] }, topic.title))
    ] })
  ] });
}
export {
  DEVICE_MENU_LABEL,
  DEVICE_SWITCH_HELP,
  LoginHelp,
  visibleHelpTopics
};

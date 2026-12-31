import { jsx, jsxs } from "/vendor/jsx.js";
import { useState } from "/vendor/react.js";
import { bodyTextStyle, inputStyle, messageStyle, pageStyle, panelStyle, panelTitleStyle, primaryButton, secondaryButton } from "../../components/security/panel-styles.js";
import { signupWithPasskey } from "../../lib/passkey-account-api.js";
import { MAX_DISPLAY_NAME, normalizeDisplayName, savePendingDisplayName } from "../../lib/pending-display-name.js";
import { onboardingUrl, readReturnPath } from "./onboarding-return.js";
import { venueChallengeForSignup } from "../../lib/venue-check.js";
import { useVenueCheck } from "./useVenueCheck.js";
import { VenueCheckPanel } from "./VenueCheckPanel.js";
import { readVobToken } from "./vob-link.js";
const VENUE_CHALLENGE_INVALID = "venue_challenge_invalid";
const VOB_TOKEN_INVALID = "vob_token_invalid";
function StartPage() {
  const returnTo = readReturnPath(window.location.search);
  const [name, setName] = useState("");
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const [outsideVenue, setOutsideVenue] = useState(false);
  const [vobToken] = useState(() => readVobToken(window.location.search));
  const venue = useVenueCheck(vobToken === null);
  const venueChallengeId = vobToken ? void 0 : venueChallengeForSignup(venue.state);
  const valid = normalizeDisplayName(name) !== null && (vobToken !== null || venueChallengeId !== void 0 || outsideVenue);
  const start = async () => {
    const normalized = normalizeDisplayName(name);
    if (!normalized) return;
    setBusy(true);
    setError("");
    savePendingDisplayName(normalized);
    try {
      await signupWithPasskey(vobToken ? { vobToken } : { venueChallengeId });
      window.location.assign(onboardingUrl(returnTo));
    } catch (e) {
      const err = e;
      if (err.code === VOB_TOKEN_INVALID) {
        setError("登録リンクが使えなくなりました (期限切れ・使用済み・サーバー未参加・連携済み)。アカウントは作られていません。V.O.B の Discord でもう一度 /登録 を実行してください。");
      } else if (err.code === VENUE_CHALLENGE_INVALID) {
        setError("会場の確認が使えなくなりました。アカウントは作られていません。もう一度確かめるか、会場の外から続けてください。");
        venue.retry();
      } else {
        setError(err.name === "NotAllowedError" || err.name === "AbortError" ? "パスキーの作成が完了しませんでした。アカウントは作られていません。もう一度「はじめる」を押してください。" : err.message);
      }
      setBusy(false);
    }
  };
  const back = () => {
    window.location.assign(`/login?${new URLSearchParams({ redirect: returnTo }).toString()}`);
  };
  return jsxs("main", { style: pageStyle, children: [
    jsx("h1", { style: { fontSize: "1.4rem", fontWeight: 700 }, children: "Cernere をはじめる" }),
    vobToken ? jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: "V.O.B からの登録" }),
      jsx("p", { style: bodyTextStyle, children: "Discord で受け取ったリンクで登録します。V.O.B のメンバーとして作られます。" })
    ] }) : jsx(
      VenueCheckPanel,
      {
        state: venue.state,
        outsideVenue,
        busy,
        onRetry: venue.retry,
        onOutsideVenueChange: setOutsideVenue
      }
    ),
    jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: "👤 名前" }),
      jsx("p", { style: bodyTextStyle, children: "Cernere とつながるサービスに表示される名前です。あとから変えられます。" }),
      error && jsx("div", { role: "alert", style: messageStyle(true), children: error }),
      jsx(
        "input",
        {
          value: name,
          maxLength: MAX_DISPLAY_NAME,
          autoComplete: "nickname",
          onChange: (e) => setName(e.target.value),
          onKeyDown: (e) => {
            if (e.key === "Enter" && valid && !busy) void start();
          },
          placeholder: "表示名",
          style: inputStyle
        }
      ),
      jsx("p", { style: { ...bodyTextStyle, marginTop: "0.75rem" }, children: "「はじめる」を押すと、この端末にパスキーを作成します。作成を終えたときにアカウントができます。" }),
      jsx("button", { type: "button", onClick: () => {
        void start();
      }, disabled: busy || !valid, style: { ...primaryButton(busy || !valid), marginTop: "0.5rem" }, children: busy ? "パスキーの作成を待っています…" : "はじめる" })
    ] }),
    jsx("button", { type: "button", onClick: back, disabled: busy, style: secondaryButton(busy), children: "パスキーを持っている (ログインに戻る)" })
  ] });
}
export {
  StartPage
};

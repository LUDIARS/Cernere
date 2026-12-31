import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { useEffect, useState } from "/vendor/react.js";
import { primaryButton, bodyTextStyle } from "../../components/security/panel-styles.js";
import { hasRegisteredPasskeyCookie } from "../../lib/login-cookie.js";
import { startUrl } from "../onboarding/onboarding-return.js";
import { deviceRegistration } from "../../lib/composite-device-key.js";
import { LoginHelp } from "./LoginHelp.js";
function LoginEntry({ returnTo, onLogin, busy = false, children }) {
  const [rememberDevice, setRememberDevice] = useState(false);
  const query = new URLSearchParams(window.location.search);
  const client = query.get("code_audience") === "kiosk" ? null : query.get("client_id");
  const [serviceDevice, setServiceDevice] = useState(false);
  const [registered, setRegistered] = useState(false);
  useEffect(() => {
    if (!client) return;
    let active = true;
    void (async () => {
      const reply = await fetch("/api/auth/composite/allowed-origins");
      if (!reply.ok || (await reply.json()).deviceProof !== true) return;
      const saved = await deviceRegistration(client);
      if (active) {
        setServiceDevice(true);
        setRegistered(!!saved);
      }
    })().catch(() => {
    });
    return () => {
      active = false;
    };
  }, [client]);
  const [returning] = useState(hasRegisteredPasskeyCookie);
  const button = { ...primaryButton(busy), width: "100%", marginTop: "0.5rem", padding: "0.6rem", border: "none", borderRadius: "4px", fontWeight: 600 };
  return jsxs("section", { style: { width: "100%", maxWidth: 400, background: "var(--bg-surface, #fff)", border: "1px solid var(--border, #ccc)", borderRadius: "var(--radius, 8px)", boxSizing: "border-box", padding: "2rem clamp(1rem, 5vw, 2rem)" }, children: [
    jsx(LoginHelp, { phoneLoginAvailable: !returning }),
    jsx("h1", { style: { textAlign: "center", fontSize: "1.5rem", fontWeight: 700, marginBottom: "1.5rem" }, children: "Cernere" }),
    serviceDevice && jsxs(Fragment, { children: [
      registered && jsx("button", { type: "button", disabled: busy, onClick: () => onLogin({ crossDevice: false, registeredDevice: true }), children: "登録端末でログイン" }),
      jsxs("label", { style: { display: "block" }, children: [
        jsx(
          "input",
          {
            type: "checkbox",
            checked: rememberDevice,
            disabled: busy,
            onChange: (e) => setRememberDevice(e.target.checked)
          }
        ),
        "パスキーでログインしてこの端末を登録する"
      ] })
    ] }),
    returning || rememberDevice ? jsx("button", { type: "button", disabled: busy, style: button, onClick: () => onLogin({ crossDevice: false, rememberDevice }), children: "パスキーでログイン" }) : jsxs(Fragment, { children: [
      jsx("button", { type: "button", disabled: busy, style: button, onClick: () => window.location.assign(startUrl(returnTo)), children: "はじめて使う" }),
      jsx("p", { style: bodyTextStyle, children: "新規アカウントで登録します" }),
      jsx("button", { type: "button", disabled: busy, style: button, onClick: () => onLogin({ crossDevice: true }), children: "スマホでログイン" })
    ] }),
    children,
    jsx("p", { style: { marginTop: "3rem", marginBottom: 0, textAlign: "right", fontSize: "0.8rem" }, children: jsx("a", { href: `/recover?${new URLSearchParams({ return: returnTo })}`, children: "アカウントを復旧する" }) })
  ] });
}
export {
  LoginEntry
};

import { jsx, jsxs } from "/vendor/jsx.js";
import { useState } from "/vendor/react.js";
import { panelStyle, panelTitleStyle, bodyTextStyle, inputStyle, messageStyle, primaryButton } from "../../components/security/panel-styles.js";
import { getStoredUser, profile, setStoredUser } from "../../lib/api.js";
import { signalCurrentUserName } from "../../lib/webauthn-signal.js";
const MAX_NAME = 80;
function NameStep({ onDone }) {
  const [name, setName] = useState("");
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const save = async () => {
    const trimmed = name.trim();
    if (!trimmed) return;
    setBusy(true);
    setError("");
    try {
      await profile.setDisplayName(trimmed);
      const stored = getStoredUser();
      if (stored) {
        setStoredUser({ ...stored, name: trimmed });
        void signalCurrentUserName(stored.id, trimmed);
      }
      onDone();
    } catch (e) {
      setError(e.message);
    } finally {
      setBusy(false);
    }
  };
  return jsxs("div", { style: panelStyle, children: [
    jsx("h2", { style: panelTitleStyle, children: "👤 名前" }),
    jsx("p", { style: bodyTextStyle, children: "Cernere とつながるサービスに表示される名前です。あとから変えられます。" }),
    error && jsx("div", { role: "alert", style: messageStyle(true), children: error }),
    jsx(
      "input",
      {
        value: name,
        maxLength: MAX_NAME,
        autoComplete: "nickname",
        onChange: (e) => setName(e.target.value),
        onKeyDown: (e) => {
          if (e.key === "Enter") void save();
        },
        placeholder: "表示名",
        style: inputStyle
      }
    ),
    jsx("button", { type: "button", onClick: () => {
      void save();
    }, disabled: busy || !name.trim(), style: { ...primaryButton(busy || !name.trim()), marginTop: "0.75rem" }, children: "保存して次へ" })
  ] });
}
export {
  NameStep
};

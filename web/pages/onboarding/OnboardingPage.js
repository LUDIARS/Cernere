import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { useEffect, useState } from "/vendor/react.js";
import { AlertTargetsPanel } from "../../components/security/AlertTargetsPanel.js";
import { PairingPanel } from "../../components/security/PairingPanel.js";
import { RecoveryCodePanel } from "../../components/security/RecoveryCodePanel.js";
import { bodyTextStyle, pageStyle, primaryButton, secondaryButton } from "../../components/security/panel-styles.js";
import { useAuth } from "../../contexts/AuthContext.js";
import { isMobileDevice } from "../../lib/device-kind.js";
import { recoveryCode } from "../../lib/passkey-account-api.js";
import { userAccess } from "../../lib/user-access-api.js";
import { clearPendingDisplayName, takePendingDisplayName } from "../../lib/pending-display-name.js";
import { getStoredUser, profile, setStoredUser } from "../../lib/api.js";
import { signupFieldsApi } from "../../lib/signup-fields-api.js";
import { signalCurrentUserName } from "../../lib/webauthn-signal.js";
import { NameStep } from "./NameStep.js";
import { ServiceFieldsStep } from "./ServiceFieldsStep.js";
import { readReturnPath } from "./onboarding-return.js";
function OnboardingPage() {
  const { user } = useAuth();
  const returnTo = readReturnPath(window.location.search);
  const mobile = isMobileDevice();
  const federated = new URLSearchParams(window.location.search).get("federated") === "1";
  const [step, setStep] = useState(user?.name ? "recovery" : "name");
  const [recovery, setRecovery] = useState(null);
  const [saved, setSaved] = useState(false);
  const [error, setError] = useState("");
  const [service, setService] = useState(null);
  const [serviceChecked, setServiceChecked] = useState(false);
  const [serviceDone, setServiceDone] = useState(false);
  useEffect(() => {
    recoveryCode.status().then(setRecovery).catch((e) => setError(e.message));
  }, []);
  useEffect(() => {
    let cancelled = false;
    signupFieldsApi.forReturn(returnTo).then((result) => {
      if (!cancelled && result && result.fields.length > 0) setService(result);
    }).catch(() => void 0).finally(() => {
      if (!cancelled) setServiceChecked(true);
    });
    return () => {
      cancelled = true;
    };
  }, [returnTo]);
  useEffect(() => {
    if (serviceChecked && service && !serviceDone && step === "recovery") setStep("service");
  }, [serviceChecked, service, serviceDone, step]);
  useEffect(() => {
    if (user?.name) return;
    const pending = takePendingDisplayName();
    if (!pending) return;
    profile.setDisplayName(pending).then(() => {
      clearPendingDisplayName();
      const stored = getStoredUser();
      if (stored) {
        setStoredUser({ ...stored, name: pending });
        void signalCurrentUserName(stored.id, pending);
      }
      setStep((current) => current === "name" ? "recovery" : current);
    }).catch(() => {
    });
  }, [user?.name]);
  const finish = async () => {
    const access = await userAccess.status().catch(() => null);
    if (access && access.status !== "active") {
      window.location.assign(`/access?${new URLSearchParams({ return: returnTo }).toString()}`);
      return;
    }
    window.location.assign(returnTo);
  };
  const afterRecovery = () => setStep(mobile || federated ? "alerts" : "phone");
  return jsxs("main", { style: pageStyle, children: [
    jsx("h1", { style: { fontSize: "1.4rem", fontWeight: 700 }, children: "Cernere へようこそ" }),
    jsx("p", { style: bodyTextStyle, children: "はじめに、いくつか設定します。" }),
    error && jsx("p", { role: "alert", style: { color: "var(--red)" }, children: error }),
    step === "name" && jsx(NameStep, { onDone: () => setStep("recovery") }),
    step === "service" && service && jsx(ServiceFieldsStep, { service, onDone: () => {
      setServiceDone(true);
      setStep("recovery");
    } }),
    step === "recovery" && recovery && serviceChecked && jsxs(Fragment, { children: [
      recovery.hasActiveCode && !saved ? jsx("p", { style: bodyTextStyle, children: "リカバリー QR は発行済みです。" }) : jsx(
        RecoveryCodePanel,
        {
          withoutProof: recovery.canIssueWithoutProof,
          hasActiveCode: recovery.hasActiveCode,
          onSaved: () => setSaved(true)
        }
      ),
      jsx(
        "button",
        {
          type: "button",
          onClick: afterRecovery,
          disabled: !saved && !recovery.hasActiveCode,
          style: { ...primaryButton(!saved && !recovery.hasActiveCode), marginTop: "1rem" },
          children: "次へ"
        }
      )
    ] }),
    step === "phone" && jsxs(Fragment, { children: [
      jsx(PairingPanel, { title: "📱 スマホでも使えるようにする", onAdded: () => setStep("alerts") }),
      jsx("p", { style: bodyTextStyle, children: "この PC のパスキーは他の端末に移せません。PC を変えたときに困らないよう、スマホのパスキーも登録しておくことをおすすめします。" }),
      jsx("button", { type: "button", onClick: () => setStep("alerts"), style: secondaryButton(false), children: "スマホを持っていない / あとで設定する" })
    ] }),
    step === "alerts" && jsxs(Fragment, { children: [
      jsx(AlertTargetsPanel, {}),
      jsx("p", { style: bodyTextStyle, children: "通知はあとからでも「セキュリティ」画面で設定できます。" }),
      jsx("button", { type: "button", onClick: () => {
        void finish();
      }, style: { ...primaryButton(false), marginTop: "1rem" }, children: "完了" })
    ] })
  ] });
}
export {
  OnboardingPage
};

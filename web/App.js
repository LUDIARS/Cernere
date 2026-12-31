import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { ConcordiaApprovalPage } from "./pages/ConcordiaApprovalPage.js";
import { BrowserRouter, Routes, Route, Navigate } from "/vendor/router.js";
import { AuthProvider, useAuth } from "./contexts/AuthContext.js";
import { AppLayout } from "./components/AppLayout.js";
import { LoginPage } from "./pages/LoginPage.js";
import { DashboardPage } from "./pages/DashboardPage.js";
import { ProfilePage } from "./pages/ProfilePage.js";
import { DataOptOutPage } from "./pages/DataOptOutPage.js";
import { OrganizationsPage } from "./pages/OrganizationsPage.js";
import { OidcClientsPage } from "./pages/admin/OidcClientsPage.js";
import { EnterpriseConnectionsPage } from "./pages/admin/EnterpriseConnectionsPage.js";
import { CompositeLoginPage } from "./pages/composite/CompositeLoginPage.js";
import { CompositeCallbackPage } from "./pages/composite/CompositeCallbackPage.js";
import { DeviceRegisterPage } from "./pages/DeviceRegisterPage.js";
import { OidcConsentPage } from "./pages/oidc/OidcConsentPage.js";
import { ConsentPage } from "./pages/consent/ConsentPage.js";
import { CheckinPage } from "./pages/CheckinPage.js";
import { OnboardingPage } from "./pages/onboarding/OnboardingPage.js";
import { StartPage } from "./pages/onboarding/StartPage.js";
import { onboardingUrl } from "./pages/onboarding/onboarding-return.js";
import { AccessPage } from "./pages/AccessPage.js";
import { AccessReviewPage } from "./pages/admin/AccessReviewPage.js";
import { AccessGate } from "./components/AccessGate.js";
import { DevicesAndLoginPage } from "./pages/devices/DevicesAndLoginPage.js";
import { RegisteredServicesPage } from "./pages/services/RegisteredServicesPage.js";
import { PasskeyRecoveryPage } from "./pages/PasskeyRecoveryPage.js";
import { RecoveryQrPage } from "./pages/RecoveryQrPage.js";
import { AccountRecoveryPage } from "./pages/admin/AccountRecoveryPage.js";
import { OnsiteKiosksPage } from "./pages/admin/OnsiteKiosksPage.js";
import { DiscordBotPage } from "./pages/admin/DiscordBotPage.js";
import { WorkloadAuthorityPage } from "./pages/admin/WorkloadAuthorityPage.js";
import { ContinueMenuPage } from "./pages/continue/ContinueMenuPage.js";
import { JoinRequestPage } from "./pages/federate/JoinRequestPage.js";
import { ApprovePage } from "./pages/federate/ApprovePage.js";
import { FederationPage } from "./pages/settings/FederationPage.js";
import { PasskeyEnrollmentPage } from "./pages/PasskeyEnrollmentPage.js";
function RequireAuth({ children }) {
  const { user, loading } = useAuth();
  if (loading) {
    return jsx("div", { style: { display: "flex", alignItems: "center", justifyContent: "center", minHeight: "100vh" }, children: jsx("span", { style: { color: "var(--text-muted)" }, children: "Loading..." }) });
  }
  if (!user) return jsx(Navigate, { to: "/login", replace: true });
  if (!user.name) return jsx(Navigate, { to: onboardingUrl(window.location.pathname), replace: true });
  return jsx(Fragment, { children });
}
function AppRoutes() {
  const { user, loading } = useAuth();
  if (loading) {
    return jsx("div", { style: { display: "flex", alignItems: "center", justifyContent: "center", minHeight: "100vh" }, children: jsx("span", { style: { color: "var(--text-muted)" }, children: "Loading..." }) });
  }
  return jsxs(Routes, { children: [
    jsx(Route, { path: "/settings/concordia-approval", element: jsx(ConcordiaApprovalPage, {}) }),
    jsx(Route, { path: "/recover", element: jsx(PasskeyRecoveryPage, {}) }),
    jsx(Route, { path: "/recover/qr", element: jsx(RecoveryQrPage, {}) }),
    jsx(Route, { path: "/composite/login", element: jsx(CompositeLoginPage, {}) }),
    jsx(Route, { path: "/composite/callback", element: jsx(CompositeCallbackPage, {}) }),
    jsx(Route, { path: "/oidc/consent", element: jsx(OidcConsentPage, {}) }),
    jsx(Route, { path: "/consent", element: jsx(ConsentPage, {}) }),
    jsx(Route, { path: "/checkin", element: jsx(CheckinPage, {}) }),
    jsx(Route, { path: "/device-register", element: jsx(DeviceRegisterPage, {}) }),
    jsx(Route, { path: "/login", element: user ? jsx(Navigate, { to: "/", replace: true }) : jsx(LoginPage, {}) }),
    jsx(Route, { path: "/continue", element: jsx(ContinueMenuPage, {}) }),
    jsx(Route, { path: "/passkeys/register", element: jsx(PasskeyEnrollmentPage, {}) }),
    jsx(Route, { path: "/federate/join", element: jsx(JoinRequestPage, {}) }),
    jsx(Route, { path: "/federate/approve", element: jsx(ApprovePage, {}) }),
    jsx(Route, { path: "/start", element: user ? jsx(Navigate, { to: "/", replace: true }) : jsx(StartPage, {}) }),
    jsx(Route, { path: "/onboarding", element: user ? jsx(OnboardingPage, {}) : jsx(Navigate, { to: "/login", replace: true }) }),
    jsxs(Route, { element: jsx(RequireAuth, { children: jsx(AccessGate, { children: jsx(AppLayout, {}) }) }), children: [
      jsx(Route, { path: "/", element: jsx(RegisteredServicesPage, {}) }),
      jsx(Route, { path: "/admin/services", element: jsx(DashboardPage, {}) }),
      jsx(Route, { path: "/profile", element: jsx(ProfilePage, {}) }),
      jsx(Route, { path: "/devices", element: jsx(DevicesAndLoginPage, {}) }),
      jsx(Route, { path: "/security", element: jsx(Navigate, { to: "/devices", replace: true }) }),
      jsx(Route, { path: "/settings/federation", element: jsx(FederationPage, {}) }),
      jsx(Route, { path: "/access", element: jsx(AccessPage, {}) }),
      jsx(Route, { path: "/admin/access", element: jsx(AccessReviewPage, {}) }),
      jsx(Route, { path: "/account-recovery", element: jsx(AccountRecoveryPage, {}) }),
      jsx(Route, { path: "/data-optout", element: jsx(DataOptOutPage, {}) }),
      jsx(Route, { path: "/organizations", element: jsx(OrganizationsPage, {}) }),
      jsx(Route, { path: "/oidc-clients", element: jsx(OidcClientsPage, {}) }),
      jsx(Route, { path: "/enterprise", element: jsx(EnterpriseConnectionsPage, {}) }),
      jsx(Route, { path: "/onsite-kiosks", element: jsx(OnsiteKiosksPage, {}) }),
      jsx(Route, { path: "/admin/workloads", element: jsx(WorkloadAuthorityPage, {}) }),
      jsx(Route, { path: "/admin/discord-bot", element: jsx(DiscordBotPage, {}) })
    ] })
  ] });
}
function App() {
  return jsx(BrowserRouter, { children: jsx(AuthProvider, { children: jsx(AppRoutes, {}) }) });
}
export {
  App as default
};

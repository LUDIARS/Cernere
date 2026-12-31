import { installBrowserResumeReload, isWebAuthnActive } from "/composite/index.js";
import { wsClient } from "./ws-client.js";
const AUTH_PATH = /^\/(?:login|start|composite|recover|continue|passkeys|device-register|checkin|consent|oidc\/consent|onboarding|federate)(?:\/|$)/;
function installAuthenticatedPageRecovery() {
  return installBrowserResumeReload({
    window,
    document,
    canReload: () => !AUTH_PATH.test(window.location.pathname) && !isWebAuthnActive(),
    isConnectionStale: () => !wsClient.connected,
    reload: () => window.location.reload()
  });
}
export {
  installAuthenticatedPageRecovery
};

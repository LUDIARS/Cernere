import {
  startAuthentication as authenticate,
  startRegistration as register
} from "/vendor/webauthn.js";
let activeCeremonies = 0;
function isWebAuthnActive() {
  return activeCeremonies > 0;
}
async function duringCeremony(operation) {
  activeCeremonies++;
  try {
    return await operation();
  } finally {
    activeCeremonies--;
  }
}
const startAuthentication = (options) => duringCeremony(() => authenticate(options));
const startRegistration = (options) => duringCeremony(() => register(options));
export {
  isWebAuthnActive,
  startAuthentication,
  startRegistration
};

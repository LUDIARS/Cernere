import { jsx } from "/vendor/jsx.js";
import { JoinRequestPage } from "./federate/JoinRequestPage.js";
function PasskeyEnrollmentPage() {
  return jsx(JoinRequestPage, { newDevice: true });
}
export {
  PasskeyEnrollmentPage
};

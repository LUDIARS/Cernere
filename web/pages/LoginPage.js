import { jsx } from "/vendor/jsx.js";
import { CompositeLoginPage } from "./composite/CompositeLoginPage.js";
function LoginPage() {
  return jsx(CompositeLoginPage, { self: true });
}
export {
  LoginPage
};

import { wsClient } from "./ws-client.js";
import { initialSignupValues, isSignupFieldVisible, requiredFilled } from "./signup-fields-form.js";
const signupFieldsApi = {
  /** オンボーディングの戻り先からログイン先サービスの入力項目を引く。対象が無ければ null。 */
  forReturn(returnTo) {
    return wsClient.sendCommand("signup_fields", "for_return", { returnTo });
  },
  save(projectKey, fields) {
    return wsClient.sendCommand("signup_fields", "save", { projectKey, fields });
  }
};
export {
  initialSignupValues,
  isSignupFieldVisible,
  requiredFilled,
  signupFieldsApi
};

// Domain: authentication
#include <cstdio>
#include "platform.hpp"
int main() {
    try {
        owner::Platform os;
        if (!os.module) {
            std::puts("UNVERIFIED: system WebAuthn unavailable on this runner");
            return 77;
        }
        BOOL available=FALSE;
        const auto version=os.version();
        const auto availability=os.available(&available);
        std::printf("System WebAuthn API %lu, UV platform query HRESULT %08lx, available %d\n",
                    version,static_cast<unsigned long>(availability),available);
        WEBAUTHN_CREDENTIAL_LIST empty{};
        auto options=owner::assertion_options(empty);
        owner::require(options.dwAuthenticatorAttachment==WEBAUTHN_AUTHENTICATOR_ATTACHMENT_ANY &&
                       options.dwUserVerificationRequirement==WEBAUTHN_USER_VERIFICATION_REQUIREMENT_REQUIRED &&
                       options.pAllowCredentialList==&empty);
        // Exercise the real OS rejection path. No RP, credential, challenge,
        // client data, account access, dialog approval or simulated assertion.
        WEBAUTHN_CLIENT_DATA invalid{WEBAUTHN_CLIENT_DATA_CURRENT_VERSION,0,nullptr,WEBAUTHN_HASH_ALGORITHM_SHA_256};
        PWEBAUTHN_ASSERTION result=nullptr;
        options.dwTimeoutMilliseconds=1000;
        const auto hr=os.get(GetDesktopWindow(),L"",&invalid,&options,&result);
        if (result) os.release(result);
        owner::require(FAILED(hr) && !result);
        std::printf("PASS WebAuthNAuthenticatorGetAssertion rejected empty request HRESULT %08lx; no user UV tested\n",
                    static_cast<unsigned long>(hr));
        return 0;
    } catch (...) { return 1; }
}

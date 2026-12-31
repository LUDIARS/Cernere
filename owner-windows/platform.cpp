// Domain: authentication
#include <lapilli/crypto.hpp>
#include <cstring>
#include <memory>
#include "platform.hpp"

namespace owner {
DWORD Platform::version() const {
    return api<decltype(&WebAuthNGetApiVersionNumber)>("WebAuthNGetApiVersionNumber")();
}
HRESULT Platform::available(BOOL* supported) const {
    return api<decltype(&WebAuthNIsUserVerifyingPlatformAuthenticatorAvailable)>(
        "WebAuthNIsUserVerifyingPlatformAuthenticatorAvailable")(supported);
}
HRESULT Platform::get(HWND window,LPCWSTR rp,PCWEBAUTHN_CLIENT_DATA data,
                      PCWEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS options,PWEBAUTHN_ASSERTION* result) const {
    return api<decltype(&WebAuthNAuthenticatorGetAssertion)>("WebAuthNAuthenticatorGetAssertion")(
        window,rp,data,options,result);
}
void Platform::release(PWEBAUTHN_ASSERTION result) const {
    api<decltype(&WebAuthNFreeAssertion)>("WebAuthNFreeAssertion")(result);
}
WEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS assertion_options(WEBAUTHN_CREDENTIAL_LIST& allowed) {
    WEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS options{};
    options.dwVersion=WEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS_VERSION_4;
    options.dwTimeoutMilliseconds=55000;
    options.pAllowCredentialList=&allowed;
    // The system chooser can use a local
    // passkey or a nearby phone, but only for the pinned credential.
    options.dwAuthenticatorAttachment=WEBAUTHN_AUTHENTICATOR_ATTACHMENT_ANY;
    options.dwUserVerificationRequirement=WEBAUTHN_USER_VERIFICATION_REQUIREMENT_REQUIRED;
    return options;
}
Json Platform::assert_owner(HWND window,const std::string& rp,const std::string& id,const std::string& client) const {
    using namespace lapilli::crypto;
    // API 6 introduced the hybrid transport. Do not require a local Hello
    // credential or a positive platform-authenticator availability result.
    require(window && version()>=6);
    auto raw=base64url_decode(id).value();
    require(!raw.empty() && raw.size()<=1024 && base64url_encode(raw)==id && client.size()<=4096);
    WEBAUTHN_CREDENTIAL_EX credentialInput{WEBAUTHN_CREDENTIAL_EX_CURRENT_VERSION,static_cast<DWORD>(raw.size()),
        reinterpret_cast<PBYTE>(raw.data()),WEBAUTHN_CREDENTIAL_TYPE_PUBLIC_KEY,
        WEBAUTHN_CTAP_TRANSPORT_INTERNAL|WEBAUTHN_CTAP_TRANSPORT_HYBRID};
    PWEBAUTHN_CREDENTIAL_EX ref=&credentialInput;
    WEBAUTHN_CREDENTIAL_LIST allowed{1,&ref};
    auto options=assertion_options(allowed);
    auto bytes=client;
    WEBAUTHN_CLIENT_DATA data{WEBAUTHN_CLIENT_DATA_CURRENT_VERSION,static_cast<DWORD>(bytes.size()),
        reinterpret_cast<PBYTE>(bytes.data()),WEBAUTHN_HASH_ALGORITHM_SHA_256};
    const std::wstring domain(rp.begin(),rp.end());
    PWEBAUTHN_ASSERTION response=nullptr;
    auto free_assertion=api<decltype(&WebAuthNFreeAssertion)>("WebAuthNFreeAssertion");
    const auto hr=get(window,domain.c_str(),&data,&options,&response);
    std::unique_ptr<WEBAUTHN_ASSERTION,decltype(free_assertion)> result(response,free_assertion);
    require(hr==S_OK && result && bytes==client);
    const auto& credential=result->Credential;
    require(credential.pbId && credential.cbId==raw.size() && !std::memcmp(credential.pbId,raw.data(),raw.size()) &&
            credential.pwszCredentialType && std::wstring_view(credential.pwszCredentialType)==WEBAUTHN_CREDENTIAL_TYPE_PUBLIC_KEY);
    require(result->pbAuthenticatorData && result->cbAuthenticatorData>=37 && result->cbAuthenticatorData<=4096 &&
            result->pbSignature && result->cbSignature && result->cbSignature<=1024);
    const std::string_view auth(reinterpret_cast<const char*>(result->pbAuthenticatorData),result->cbAuthenticatorData);
    const std::string_view signature(reinterpret_cast<const char*>(result->pbSignature),result->cbSignature);
    require(auth.substr(0,32)==sha256_raw(rp) && (static_cast<unsigned char>(auth[32])&5)==5);
    return {{"type","public-key"},{"id",id},{"rawId",id},{"response",{
        {"clientDataJSON",base64url_encode(client)},{"authenticatorData",base64url_encode(auth)},
        {"signature",base64url_encode(signature)}}}};
}
}

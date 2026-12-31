// Domain: authentication
#pragma once
#include "client.hpp"
#include <windows.h>
#include <webauthn.h>

namespace owner {
// No provider DLL search in the current directory, no plug-in selection.
struct Platform {
    HMODULE module=LoadLibraryExW(L"webauthn.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    ~Platform() { if (module) FreeLibrary(module); }
    template<class T> T api(const char* name) const {
        require(module!=nullptr);
        const auto fn=GetProcAddress(module,name);
        require(fn!=nullptr);
        return reinterpret_cast<T>(fn);
    }
    DWORD version() const;
    HRESULT available(BOOL* supported) const;
    HRESULT get(HWND window,LPCWSTR rp,PCWEBAUTHN_CLIENT_DATA data,PCWEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS options,
                PWEBAUTHN_ASSERTION* result) const;
    void release(PWEBAUTHN_ASSERTION result) const;
    Json assert_owner(HWND window,const std::string& rp,const std::string& id,const std::string& client) const;
};
WEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS assertion_options(WEBAUTHN_CREDENTIAL_LIST& allowed);
}

// Domain: authentication
// Windows console only. The fixed OpenSSH child relays TLS records, never
// plaintext values, credentials, arguments or a command supplied by a caller.
#include <lapilli/crypto.hpp>
#include <openssl/crypto.h>
#include <array>
#include <cstdio>
#include <memory>
#include <vector>
#include <type_traits>
#include "platform.hpp"
#include <aclapi.h>
#include <shlobj.h>

namespace owner {
namespace {
struct Handle {
    HANDLE value=INVALID_HANDLE_VALUE;
    Handle()=default;
    explicit Handle(HANDLE h):value(h) { require(h && h!=INVALID_HANDLE_VALUE); }
    Handle(const Handle&)=delete;
    Handle& operator=(const Handle&)=delete;
    ~Handle() { if (value && value!=INVALID_HANDLE_VALUE) CloseHandle(value); }
};
std::wstring home() {
    PWSTR local=nullptr;
    require(SHGetKnownFolderPath(FOLDERID_LocalAppData,KF_FLAG_DEFAULT,nullptr,&local)==S_OK);
    std::wstring path(local);
    CoTaskMemFree(local);
    require(path.size()>3 && path[1]==L':' && GetDriveTypeW(path.substr(0,3).c_str())==DRIVE_FIXED);
    return path+L"\\CernerePrivateOwner";
}
void private_acl(HANDLE object) {
    Handle token;
    require(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token.value)!=0);
    DWORD length=0;
    GetTokenInformation(token.value,TokenUser,nullptr,0,&length);
    std::vector<BYTE> data(length);
    require(length && GetTokenInformation(token.value,TokenUser,data.data(),length,&length));
    const auto sid=reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid;
    PSID ownerSid=nullptr;
    PACL dacl=nullptr;
    PSECURITY_DESCRIPTOR descriptor=nullptr;
    require(GetSecurityInfo(object,SE_FILE_OBJECT,OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION,
                            &ownerSid,nullptr,&dacl,nullptr,&descriptor)==ERROR_SUCCESS);
    std::unique_ptr<std::remove_pointer_t<HLOCAL>,decltype(&LocalFree)> guard(static_cast<HLOCAL>(descriptor),LocalFree);
    require(ownerSid && EqualSid(sid,ownerSid) && dacl && IsValidAcl(dacl) && dacl->AceCount);
    for (DWORD i=0;i<dacl->AceCount;++i) {
        void* raw=nullptr;
        require(GetAce(dacl,i,&raw)!=0);
        auto* ace=static_cast<ACCESS_ALLOWED_ACE*>(raw);
        require(ace->Header.AceType==ACCESS_ALLOWED_ACE_TYPE && IsValidSid(&ace->SidStart) &&
                (EqualSid(sid,&ace->SidStart) || IsWellKnownSid(&ace->SidStart,WinLocalSystemSid)));
    }
    BY_HANDLE_FILE_INFORMATION info{};
    require(GetFileInformationByHandle(object,&info) && !(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) &&
            ((info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) || info.nNumberOfLinks==1));
}
std::string ascii(const wchar_t* input) {
    std::string result;
    while (*input) {
        require(*input>=33 && *input<=126 && result.size()<128);
        result.push_back(static_cast<char>(*input++));
    }
    return result;
}
struct Terminal final:Device {
    const std::wstring directory=home();
    Handle folder{CreateFileW(directory.c_str(),READ_CONTROL|FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,
        nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
    Handle input{CreateFileW(L"CONIN$",GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr)};
    Handle output{CreateFileW(L"CONOUT$",GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr)};
    Handle reader,writer,child;
    Platform os;
    Terminal() {
        private_acl(folder.value);
        DWORD mode{};
        require(!GetSystemMetrics(SM_REMOTESESSION) && !IsDebuggerPresent() && GetConsoleWindow() &&
                GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE),&mode) &&
                GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE),&mode) &&
                GetConsoleMode(GetStdHandle(STD_ERROR_HANDLE),&mode) && os.version()>=6);
    }
    ~Terminal() override {
        if (child.value!=INVALID_HANDLE_VALUE && WaitForSingleObject(child.value,0)==WAIT_TIMEOUT)
            TerminateProcess(child.value,1);
    }
    std::string file(const char* name) override {
        const std::string leaf(name);
        const auto path=directory+L"\\"+std::wstring(leaf.begin(),leaf.end());
        Handle f(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        private_acl(f.value);
        LARGE_INTEGER size{};
        require(GetFileType(f.value)==FILE_TYPE_DISK && GetFileSizeEx(f.value,&size) &&
                size.QuadPart>0 && size.QuadPart<=16384);
        std::string body(static_cast<std::size_t>(size.QuadPart),'\0');
        DWORD n{};
        require(ReadFile(f.value,body.data(),static_cast<DWORD>(body.size()),&n,nullptr) && n==body.size());
        return body;
    }
    void display(const std::string& s) {
        DWORD n{};
        require(WriteConsoleA(output.value,s.data(),static_cast<DWORD>(s.size()),&n,nullptr) && n==s.size());
    }
    std::string digest(const std::string& description) override {
        DWORD mode{};
        require(GetConsoleMode(input.value,&mode)!=0);
        // Disable line editing and history as well as echo. Abort on control characters.
        require(SetConsoleMode(input.value,mode&~(ENABLE_ECHO_INPUT|ENABLE_LINE_INPUT|ENABLE_PROCESSED_INPUT))!=0);
        struct Input {
            HANDLE fd;
            DWORD previous;
            std::array<wchar_t,4096> wide{};
            std::string utf8;
            ~Input() {
                SecureZeroMemory(wide.data(),sizeof(wide));
                lapilli::crypto::cleanse(utf8);
                FlushConsoleInputBuffer(fd);
                SetConsoleMode(fd,previous);
            }
        } hidden{input.value,mode,{},{}};
        require(FlushConsoleInputBuffer(input.value)!=0);
        display(description+"\r\nNew value (hidden, Enter to confirm) > ");
        int length=0;
        for (;;) {
            wchar_t c{};
            DWORD n{};
            require(ReadConsoleW(input.value,&c,1,&n,nullptr) && n==1);
            if (c==L'\r' || c==L'\n') break;
            require(c>=32 && c!=127 && length<4096);
            hidden.wide[static_cast<std::size_t>(length++)]=c;
        }
        const auto count=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,hidden.wide.data(),length,nullptr,0,nullptr,nullptr);
        require(count>0 && count<=4096);
        hidden.utf8.resize(static_cast<std::size_t>(count));
        require(WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,hidden.wide.data(),length,hidden.utf8.data(),count,
                                    nullptr,nullptr)==count && hidden.utf8.find_first_not_of(' ')!=std::string::npos);
        display("\r\n");
        return lapilli::crypto::sha256_hex(hidden.utf8);
    }
    void connect() override {
        wchar_t base[MAX_PATH]{};
        auto count=GetSystemDirectoryW(base,MAX_PATH);
        require(count && count<MAX_PATH);
        const auto ssh=std::wstring(base)+L"\\OpenSSH\\ssh.exe";
        SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
        Handle to,from;
        require(CreatePipe(&to.value,&writer.value,&sa,0) && CreatePipe(&reader.value,&from.value,&sa,0) &&
                SetHandleInformation(reader.value,HANDLE_FLAG_INHERIT,0) && SetHandleInformation(writer.value,HANDLE_FLAG_INHERIT,0));
        Handle sink(CreateFileW(L"NUL",GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,nullptr));
        STARTUPINFOEXW start{};
        start.StartupInfo.cb=sizeof(start);
        start.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
        start.StartupInfo.hStdInput=to.value;
        start.StartupInfo.hStdOutput=from.value;
        start.StartupInfo.hStdError=sink.value;
        SIZE_T needed=0;
        InitializeProcThreadAttributeList(nullptr,1,0,&needed);
        std::vector<BYTE> storage(needed);
        start.lpAttributeList=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        require(InitializeProcThreadAttributeList(start.lpAttributeList,1,0,&needed)!=0);
        std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>,decltype(&DeleteProcThreadAttributeList)>
            guard(start.lpAttributeList,DeleteProcThreadAttributeList);
        HANDLE kept[]={to.value,from.value,sink.value};
        require(UpdateProcThreadAttribute(start.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                          kept,sizeof(kept),nullptr,nullptr)!=0);
        std::wstring args=L"ssh.exe -T -a -x -o BatchMode=yes -o StrictHostKeyChecking=yes -o UpdateHostKeys=no "
                          L"-o ClearAllForwardings=yes -o PermitLocalCommand=no -o ConnectTimeout=10 "
                          L"cernere-private-owner exec /usr/bin/socat STDIO UNIX-CONNECT:.local/state/cernere-private/issuer.sock";
        PROCESS_INFORMATION process{};
        require(CreateProcessW(ssh.c_str(),args.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW|EXTENDED_STARTUPINFO_PRESENT,
                               nullptr,base,&start.StartupInfo,&process)!=0);
        CloseHandle(process.hThread);
        child.value=process.hProcess;
    }
    void write(const char* bytes,int n) override {
        DWORD count{};
        require(WriteFile(writer.value,bytes,static_cast<DWORD>(n),&count,nullptr) && count==static_cast<DWORD>(n));
    }
    int read(char* bytes,int n) override {
        const auto deadline=GetTickCount64()+15000;
        DWORD available{};
        while (!available) {
            require(GetTickCount64()<deadline && PeekNamedPipe(reader.value,nullptr,0,nullptr,&available,nullptr));
            if (!available) Sleep(10);
        }
        DWORD count{};
        require(ReadFile(reader.value,bytes,static_cast<DWORD>(n),&count,nullptr)!=0);
        return static_cast<int>(count);
    }
    Json assertion(const std::string& rp,const std::string& id,const std::string& client) override {
        display("Confirm the displayed RP in Windows Security. Choose your registered passkey.\r\n");
        const auto popup=CreateWindowExW(WS_EX_APPWINDOW,L"STATIC",L"Cernere private approval",
            WS_OVERLAPPED|WS_CAPTION|WS_VISIBLE,CW_USEDEFAULT,CW_USEDEFAULT,420,90,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        require(popup!=nullptr);
        struct Window { HWND w; ~Window(){ DestroyWindow(w); } } guard{popup};
        SetForegroundWindow(popup);
        return os.assert_owner(popup,rp,id,client);
    }
    void deliver(const std::string& proof) override {
        display("One-use proof for the private Ex terminal only. Do not save, share or log.\r\n");
        display(proof);
        display("\r\n");
    }
};
}
}
int wmain(int argc,wchar_t** argv) {
    using namespace owner;
    try {
        require(SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32|LOAD_LIBRARY_SEARCH_APPLICATION_DIR)!=0);
        require(OPENSSL_init_crypto(OPENSSL_INIT_NO_LOAD_CONFIG,nullptr)==1);
        if (argc==2 && std::wstring_view(argv[1])==L"--check-os") {
            Platform os;
            if (!os.module) { std::puts("System WebAuthn unavailable"); return 2; }
            const auto version=os.version();
            BOOL local=FALSE;
            const auto hr=os.available(&local);
            std::printf("WebAuthn API %lu. Local UV query HRESULT %08lx, local available %d. No passkey tested.\n",
                        version,static_cast<unsigned long>(hr),local);
            return version>=6?0:2;
        }
        require(argc==4);
        Terminal terminal;
        approve(terminal,ascii(argv[1]),ascii(argv[2]),ascii(argv[3]));
        return 0;
    } catch (...) {
        std::fputs("Approval unavailable. Check the private audit and revision before retrying.\n",stderr);
        return 1;
    }
}

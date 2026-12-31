// Domain: authentication
// Use the OS FIDO2 tool for a non-resident credential with UP + UV.
// The authenticator PIN is requested by the OS tool directly on the tty.
#include "app/private_channel.hpp"
#include <lapilli/crypto.hpp>
#include <fcntl.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace cr::approval {
Json assertion(const std::string& device,const std::string& rp,const std::string& credential,const std::string& data) {
    using namespace lapilli::crypto;
    struct stat s{};
    check(device.starts_with("/dev/hidraw") && device.size()>11 && device.find_first_not_of("0123456789",11)==device.npos &&
          !lstat(device.c_str(),&s) && S_ISCHR(s.st_mode));
    const char* tool="/usr/bin/fido2-assert";
    check(!lstat(tool,&s) && S_ISREG(s.st_mode) && s.st_uid==0 && !(s.st_mode&0022));
    const auto hash=base64_encode(sha256_raw(data));
    const auto input=hash+"\n"+rp+"\n"+base64_encode(base64url_decode(credential).value())+"\n";
    int pair[2]{};
    check(input.size()<=4096 && socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)==0);
    const auto child=fork();
    if (child==0) {
        close(pair[0]);
        if (dup2(pair[1],0)<0 || dup2(pair[1],1)<0) _exit(1);
        close(pair[1]);
        execl(tool,tool,"-G","-p","-v",device.c_str(),static_cast<char*>(nullptr));
        _exit(1);
    }
    close(pair[1]);
    check(child>0);
    check(write(pair[0],input.data(),input.size())==static_cast<ssize_t>(input.size()));
    shutdown(pair[0],SHUT_WR);
    std::string result;
    char bytes[2048];
    for (;;) {
        const auto n=read(pair[0],bytes,sizeof(bytes));
        if (n==0) break;
        check(n>0 && result.size()<8192);
        result.append(bytes,static_cast<std::size_t>(n));
    }
    close(pair[0]);
    int status{};
    check(waitpid(child,&status,0)==child && WIFEXITED(status) && !WEXITSTATUS(status));
    std::istringstream stream(result);
    std::string expected,domain,encoded,sig,extra;
    check(std::getline(stream,expected) && std::getline(stream,domain) && std::getline(stream,encoded) &&
          std::getline(stream,sig) && !std::getline(stream,extra) && expected==hash && domain==rp);
    // fido2-assert returns a CBOR byte string. No extensions are requested.
    const auto auth=base64_decode(encoded).value();
    check(auth.size()==39 && auth[0]==0x58 && auth[1]==0x25);
    return {{"id",credential},{"rawId",credential},{"type","public-key"},
            {"response",{{"clientDataJSON",base64url_encode(data)},{"authenticatorData",base64url_encode(auth.substr(2))},
                         {"signature",base64url_encode(base64_decode(sig).value())}}}};
}
}

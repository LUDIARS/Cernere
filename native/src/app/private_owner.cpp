// Domain: authentication
// Native relying-party client. No HTTP listener, file/pipe value input, or stdout proof.
#include "app/private_channel.hpp"
#include "core/integer.hpp"
#include "core/paseto_keys.hpp"
#include "core/time.hpp"
#include <lapilli/crypto.hpp>
#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <sys/resource.h>
#include <termios.h>
#include <unistd.h>

namespace cr::approval {
namespace {
using namespace lapilli::crypto;
struct Terminal {
    int fd=::open("/dev/tty",O_RDWR|O_NOCTTY|O_CLOEXEC);
    ~Terminal() { if (fd>=0) ::close(fd); }
    void display(const std::string& text) const {
        check(fd>=0 && tcgetpgrp(fd)==getpgrp() &&
              ::write(fd,text.data(),text.size())==static_cast<ssize_t>(text.size()));
    }
    std::string digest() const {
        struct Restore {
            int fd;
            termios original{};
            bool changed=false;
            ~Restore() { if (changed) ::tcsetattr(fd,TCSAFLUSH,&original); }
        } guard{fd};
        check(!::tcgetattr(fd,&guard.original));
        auto hidden=guard.original;
        hidden.c_lflag &= ~static_cast<tcflag_t>(ECHO|ECHONL|ICANON|ISIG|IEXTEN);
        hidden.c_iflag &= ~static_cast<tcflag_t>(IXON|ISTRIP|INLCR|IGNCR);
        hidden.c_cc[VMIN]=1;
        hidden.c_cc[VTIME]=0;
        check(!::tcsetattr(fd,TCSAFLUSH,&hidden));
        guard.changed=true;
        display("New value (hidden) > ");
        struct Secret {
            std::string bytes;
            ~Secret() { cleanse(bytes); }
        } value;
        value.bytes.reserve(4096);
        for (;;) {
            char ch{};
            check(::read(fd,&ch,1)==1);
            if (ch=='\n' || ch=='\r') break;
            check(static_cast<unsigned char>(ch)>=32 && ch!=127 && value.bytes.size()<4096);
            value.bytes.push_back(ch);
        }
        check(value.bytes.find_first_not_of(' ')!=value.bytes.npos);
        return sha256_hex(value.bytes);
    }
};

void run(const std::string& directory,const std::string& device,const std::string& service,
         const std::string& key,const std::string& revision) {
    const auto pin=policy(directory);
    Json request={{"service",service},{"key",key},{"revision",core::require_integer<long long>(revision)},
                  {"valueSha256",std::string(64,'0')}};
    validate(pin,request);
    Terminal tty;
    tty.display("Private replacement at "+field(pin,"site")+" / "+service+" / "+key+" / revision "+revision+"\n");
    request["valueSha256"]=tty.digest();
    Channel channel(directory,pin,false);
    channel.send(request);
    const auto begin=channel.receive();
    const auto id=field(begin,"id");
    auto action=target(pin,request);
    action["jti"]=field(begin,"jti");
    const auto challenge=channel.challenge(action,field(begin,"nonce"));
    check(begin.size()==4 && field(begin,"challenge")==challenge && sha256_hex(id)==field(pin,"credentialSha256"));
    // The origin is the authenticated, exact DNS SAN of the pinned TLS
    // server. It is never supplied by the request or a forwarded header.
    const Json client={{"type","webauthn.get"},{"challenge",challenge},{"origin",pin.at("origin")},{"crossOrigin",false}};
    tty.display("\nConfirm with the enrolled authenticator for "+field(pin,"origin")+"\n");
    channel.send(assertion(device,field(pin,"rp"),id,client.dump()));
    auto answer=channel.receive();
    auto& proof=answer.at("proof").get_ref<std::string&>();
    check(answer.size()==1 && proof.size()<=4096 && proof.starts_with("v4.public.") &&
          proof.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.")==proof.npos);
    core::paseto::Keyset keys;
    keys.verify_keys.push_back({field(pin,"kid"),base64_decode(field(pin,"public_key")).value(),true});
    const auto claims=core::paseto::verify(keys,proof,"excubitor",core::now_ms());
    for (const auto& [name,expected]:action.items()) check(claims.at(name)==expected);
    const auto end=core::parse_iso8601(field(claims,"exp")).value();
    check(end>core::now_ms() && end-core::parse_iso8601(field(claims,"iat")).value()<=45000);
    tty.display("One-use proof for your private terminal only. Do not save or forward.\n");
    tty.display(proof);
    tty.display("\n");
    cleanse(proof);
}
}
}

int main(int argc,char** argv) {
    try {
        const rlimit limit{0,0};
        cr::approval::check(argc==6 && !setrlimit(RLIMIT_CORE,&limit));
        std::signal(SIGPIPE,SIG_IGN);
        cr::approval::run(argv[1],argv[2],argv[3],argv[4],argv[5]);
        return 0;
    } catch (...) {
        std::fputs("Owner approval unavailable. Check the audit before retrying.\n",stderr);
        return 1;
    }
}

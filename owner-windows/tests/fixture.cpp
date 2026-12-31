// Domain: authentication
// Only for #226's disposable Linux PTY/virtual authenticator integration test.
// This target and its Unix socket transport are never part of the Windows package.
#include "client.hpp"
#include "app/private_channel.hpp"
#include <lapilli/crypto.hpp>
#include <csignal>
#include <cstring>
#include <fstream>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <termios.h>
#include <unistd.h>

namespace cr::approval {
void check(bool ok) { owner::require(ok); }
}
namespace {
using namespace owner;
struct Fixture final:Device {
    std::string folder;
    int tty=::open("/dev/tty",O_RDWR|O_CLOEXEC);
    int sock=::socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);
    ~Fixture() override { close(tty);close(sock); }
    std::string file(const char* name) override {
        std::ifstream input(folder+"/"+name);
        return {std::istreambuf_iterator<char>(input),{}};
    }
    std::string digest(const std::string&) override {
        termios old{};
        require(!tcgetattr(tty,&old));
        auto mode=old;
        mode.c_lflag &= ~static_cast<tcflag_t>(ECHO|ECHONL);
        require(!tcsetattr(tty,TCSAFLUSH,&mode));
        require(::write(tty,"New value > ",12)==12);
        char buf[4097]{};
        const auto n=::read(tty,buf,sizeof(buf));
        require(!tcsetattr(tty,TCSAFLUSH,&old) && n>1 && buf[n-1]=='\n');
        return lapilli::crypto::sha256_hex({buf,static_cast<std::size_t>(n-1)});
    }
    void connect() override {
        sockaddr_un address{};
        address.sun_family=AF_UNIX;
        const auto path=folder+"/issuer.sock";
        require(path.size()<sizeof(address.sun_path));
        std::memcpy(address.sun_path,path.c_str(),path.size()+1);
        require(!::connect(sock,reinterpret_cast<sockaddr*>(&address),sizeof(address)));
    }
    void write(const char* data,int n) override { require(::write(sock,data,static_cast<std::size_t>(n))==n); }
    int read(char* data,int n) override { return static_cast<int>(::read(sock,data,static_cast<std::size_t>(n))); }
    Json assertion(const std::string& rp,const std::string& id,const std::string& client) override {
        return cr::approval::assertion("",rp,id,client);
    }
    void deliver(const std::string& proof) override {
        const auto line="\n"+proof+"\n";
        require(::write(tty,line.data(),line.size())==static_cast<ssize_t>(line.size()));
    }
};
}
int main(int argc,char** argv) {
    try {
        std::signal(SIGPIPE,SIG_IGN);
        owner::require(argc==6);
        Fixture io;
        io.folder=argv[1];
        owner::approve(io,argv[3],argv[4],argv[5]);
        return 0;
    } catch (...) { return 1; }
}

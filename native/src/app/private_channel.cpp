// Domain: authentication
#include "app/private_channel.hpp"
#include <lapilli/crypto.hpp>
#include <openssl/x509v3.h>
#include <poll.h>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace cr::approval {
using namespace lapilli::crypto;
void check(bool ok) {
    if (!ok) throw std::runtime_error("private approval refused");
}
std::string field(const Json& object, const char* key) {
    return object.at(key).get<std::string>();
}
namespace {
struct File {
    int fd;
    ~File() { if (fd>=0) ::close(fd); }
};
void protect(const std::string& path, bool directory=false) {
    struct stat s{};
    check(!::lstat(path.c_str(), &s) && s.st_uid==geteuid() && !(s.st_mode&0077) &&
          (directory ? S_ISDIR(s.st_mode) : (S_ISREG(s.st_mode) && s.st_nlink==1)));
}
bool hex(const std::string& s) {
    return s.size()==64 && s.find_first_not_of("0123456789abcdef")==s.npos;
}
std::string hostname(const Json& pin) {
    const auto origin=field(pin,"origin");
    const auto rp=field(pin,"rp");
    check(origin.starts_with("https://") && origin.size()<=261 && rp.find('.')!=rp.npos);
    const auto host=origin.substr(8);
    check(host.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-")==host.npos &&
          !host.starts_with('.') && !host.ends_with('.') && !host.contains("..") &&
          (host==rp || host.ends_with("."+rp)));
    return host;
}
std::string fingerprint(X509* cert) {
    unsigned char bytes[EVP_MAX_MD_SIZE]{};
    unsigned int size=0;
    check(cert && X509_digest(cert,EVP_sha256(),bytes,&size)==1 && size==32);
    return to_hex({reinterpret_cast<const char*>(bytes),size});
}
int transport(const std::string& path, bool server) {
    sockaddr_un address{};
    address.sun_family=AF_UNIX;
    check(path.size()<sizeof(address.sun_path));
    std::memcpy(address.sun_path,path.c_str(),path.size()+1);
    File socket{::socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0)};
    check(socket.fd>=0);
    auto* addr=reinterpret_cast<sockaddr*>(&address);
    if (server) {
        check(!::bind(socket.fd,addr,sizeof(address)));
        pollfd waiting{socket.fd,POLLIN,0};
        if (::listen(socket.fd,1) || ::poll(&waiting,1,70000)!=1 || !(waiting.revents&POLLIN)) {
            ::unlink(path.c_str());
            check(false);
        }
        const int accepted=::accept4(socket.fd,nullptr,nullptr,SOCK_CLOEXEC);
        ::unlink(path.c_str());
        check(accepted>=0);
        ::close(socket.fd);
        socket.fd=accepted;
    } else {
        check(!::connect(socket.fd,addr,sizeof(address)));
    }
    ucred peer{};
    socklen_t len=sizeof(peer);
    check(!getsockopt(socket.fd,SOL_SOCKET,SO_PEERCRED,&peer,&len) && len==sizeof(peer) && peer.uid==geteuid());
    const auto fd=socket.fd;
    socket.fd=-1;
    return fd;
}
}

Json policy(const std::string& directory) {
    check(std::filesystem::path(directory).is_absolute() && std::filesystem::canonical(directory)==directory);
    protect(directory,true);
    const auto file=directory+"/policy.json";
    protect(file);
    File fd{::open(file.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW)};
    char bytes[16385];
    const auto n=::read(fd.fd,bytes,sizeof(bytes));
    check(n>0 && n<=16384);
    auto pin=lapilli::json::parse_strict(std::string_view(bytes,static_cast<std::size_t>(n)),{{16384,512,6}});
    check(pin.size()==12 && pin.at("allow").is_object());
    for (const auto name:{"owner","org","source","kid","site"}) {
        auto s=field(pin,name);
        check(!s.empty() && s.size()<=96 &&
              s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:")==s.npos);
    }
    for (const auto name:{"serverSha256","clientSha256","credentialSha256"}) check(hex(field(pin,name)));
    check(pin.at("clientSha256")!=pin.at("serverSha256") && base64_decode(field(pin,"public_key")).value().size()==32);
    (void)hostname(pin);
    return pin;
}

void validate(const Json& pin,const Json& request) {
    const auto code=field(request,"service"), key=field(request,"key");
    check(request.size()==4 && !code.empty() && code.size()<=96 && code!="excubitor" &&
          code.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-")==code.npos &&
          !key.empty() && key.size()<=128 && key.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_")==key.npos &&
          request.at("revision").is_number_integer() && request.at("revision").get<long long>()>0 &&
          hex(field(request,"valueSha256")) &&
          pin.at("allow").at(code).at(key)==(key.ends_with("_IMAGE") ? "image-id" : "secret"));
}
Json target(const Json& pin,const Json& request) {
    validate(pin,request);
    Json out={{"iss","cernere"},{"aud","excubitor"},{"kind","settings"},{"sub","owner"},
              {"action","replace-private"},{"scope",Json::array({"vault:manage"})},
              {"amr",Json::array({"webauthn-uv","mtls"})}};
    for (const auto name:{"owner","org","source","site","kid"}) out[name]=pin.at(name);
    for (const auto name:{"service","key","revision","valueSha256"}) out[name]=request.at(name);
    return out;
}

Channel::Channel(const std::string& directory,const Json& pin,bool server) {
    const auto ca=directory+"/ca.pem", cert=directory+"/cert.pem", key=directory+"/key.pem";
    for (const auto& file:{ca,cert,key}) protect(file);
    context.reset(SSL_CTX_new(TLS_method()));
    auto* ctx=context.get();
    check(ctx && SSL_CTX_set_min_proto_version(ctx,TLS1_3_VERSION)==1 && SSL_CTX_set_num_tickets(ctx,0)==1);
    SSL_CTX_set_session_cache_mode(ctx,SSL_SESS_CACHE_OFF);
    SSL_CTX_set_verify(ctx,SSL_VERIFY_PEER|SSL_VERIFY_FAIL_IF_NO_PEER_CERT,nullptr);
    check(SSL_CTX_load_verify_locations(ctx,ca.c_str(),nullptr)==1 &&
          SSL_CTX_use_certificate_chain_file(ctx,cert.c_str())==1 &&
          SSL_CTX_use_PrivateKey_file(ctx,key.c_str(),SSL_FILETYPE_PEM)==1 && SSL_CTX_check_private_key(ctx)==1);
    tls.reset(SSL_new(ctx));
    auto* ssl=tls.get();
    check(ssl && fingerprint(SSL_get_certificate(ssl))==field(pin,server?"serverSha256":"clientSha256"));
    const auto host=hostname(pin);
    constexpr auto flags=X509_CHECK_FLAG_NO_WILDCARDS|X509_CHECK_FLAG_NEVER_CHECK_SUBJECT;
    if (server) check(X509_check_host(SSL_get_certificate(ssl),host.c_str(),host.size(),flags,nullptr)==1);
    else {
        SSL_set_hostflags(ssl,flags);
        check(SSL_set1_host(ssl,host.c_str())==1 && SSL_set_tlsext_host_name(ssl,host.c_str())==1);
    }
    File socket{transport(directory+"/issuer.sock",server)};
    auto* bio=BIO_new_socket(socket.fd,BIO_CLOSE);
    check(bio!=nullptr);
    socket.fd=-1;
    SSL_set_bio(ssl,bio,bio);
    check((server ? SSL_accept(ssl) : SSL_connect(ssl))==1 && SSL_get_verify_result(ssl)==X509_V_OK &&
          !SSL_session_reused(ssl) && fingerprint(SSL_get0_peer_certificate(ssl))==field(pin,server?"clientSha256":"serverSha256"));
}
void Channel::send(const Json& value) {
    auto bytes=value.dump()+"\n";
    const auto n=SSL_write(tls.get(),bytes.data(),static_cast<int>(bytes.size()));
    const bool sent=n>0 && static_cast<std::size_t>(n)==bytes.size();
    cleanse(bytes);
    check(sent);
}
Json Channel::receive() {
    std::string line;
    for (;;) {
        char ch{};
        check(SSL_read(tls.get(),&ch,1)==1 && line.size()<16384);
        if (ch=='\n') break;
        line.push_back(ch);
    }
    auto result=lapilli::json::parse_strict(line,{{16384,512,6}});
    cleanse(line);
    return result;
}
std::string Channel::challenge(const Json& action,const std::string& nonce) const {
    unsigned char bound[32]{};
    constexpr char label[]="EXPORTER-Cernere-private-override-v1";
    check(SSL_export_keying_material(tls.get(),bound,sizeof(bound),label,sizeof(label)-1,nullptr,0,0)==1);
    const auto exporter=to_hex({reinterpret_cast<const char*>(bound),sizeof(bound)});
    return base64url_encode(sha256_raw(Json::array({label,action,nonce,exporter}).dump()));
}
}

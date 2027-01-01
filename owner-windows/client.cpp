// Domain: authentication
// Fixed #226 transcript over an opaque byte stream. Only this endpoint knows
// the TLS client key. Neither the relay nor the OS authenticator gets the value.
#include "client.hpp"
#include "core/integer.hpp"
#include "core/paseto.hpp"
#include "core/time.hpp"
#include <lapilli/crypto.hpp>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <algorithm>
#include <memory>
#include <stdexcept>

namespace owner {
using namespace lapilli::crypto;
void require(bool ok) {
    if (!ok) throw std::runtime_error("private approval unavailable");
}
std::string text(const Json& object,const char* key) {
    return object.at(key).get<std::string>();
}
static bool hex64(const std::string& s) {
    return s.size()==64 && s.find_first_not_of("0123456789abcdef")==s.npos;
}
std::string host(const Json& pin) {
    const auto origin=text(pin,"origin"),rp=text(pin,"rp");
    require(origin.starts_with("https://") && origin.size()<=261 && rp.find('.')!=rp.npos);
    const auto name=origin.substr(8);
    require(name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-")==name.npos &&
            !name.starts_with('.') && !name.ends_with('.') && !name.contains("..") &&
            (name==rp || name.ends_with("."+rp)));
    return name;
}

Json intent(const Json& pin,const std::string& service,const std::string& key,const std::string& revision) {
    require(pin.size()==12 && pin.at("allow").is_object());
    (void)host(pin);
    for (auto label:{"serverSha256","clientSha256","credentialSha256"}) require(hex64(text(pin,label)));
    require(pin.at("serverSha256")!=pin.at("clientSha256") &&
            base64_decode(text(pin,"public_key")).value().size()==32);
    const auto rev=cr::core::require_integer<long long>(revision);
    require(rev>0 && std::to_string(rev)==revision && service!="excubitor" && !service.empty() &&
            service.size()<=96 && service.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-")==service.npos &&
            !key.empty() && key.size()<=128 && key.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_")==key.npos &&
            pin.at("allow").at(service).at(key)==(key.ends_with("_IMAGE")?"image-id":"secret"));
    // Key order is part of the exporter transcript shared with the pinned issuer.
    Json action={{"iss","cernere"},{"aud","excubitor"},{"kind","settings"},{"sub","owner"},
                 {"action","replace-private"},{"scope",Json::array({"vault:manage"})},
                 {"amr",Json::array({"webauthn-uv","mtls"})}};
    for (auto label:{"owner","org","source","site","kid"}) {
        const auto s=text(pin,label);
        require(!s.empty() && s.size()<=96 &&
                s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:")==s.npos);
        action[label]=s;
    }
    action["service"]=service;
    action["key"]=key;
    action["revision"]=rev;
    return action;
}

namespace {
template<class T,auto Free> using Handle=std::unique_ptr<T,decltype(Free)>;
std::string fingerprint(X509* cert) {
    unsigned char bytes[EVP_MAX_MD_SIZE]{};
    unsigned size=0;
    require(cert && X509_digest(cert,EVP_sha256(),bytes,&size)==1 && size==32);
    return to_hex({reinterpret_cast<const char*>(bytes),size});
}
int no_password(char*,int,int,void*) { return 0; }
struct Pem {
    std::string bytes;
    Handle<BIO,BIO_free> bio;
    explicit Pem(std::string pem):bytes(std::move(pem)),
        bio(BIO_new_mem_buf(bytes.data(),static_cast<int>(bytes.size())),BIO_free) { require(bio!=nullptr); }
    ~Pem() { cleanse(bytes); }
    Handle<X509,X509_free> certificate() {
        return {PEM_read_bio_X509(bio.get(),nullptr,no_password,nullptr),X509_free};
    }
};
class Session {
    Device& device;
    Handle<SSL_CTX,SSL_CTX_free> context{SSL_CTX_new(TLS_client_method()),SSL_CTX_free};
    Handle<SSL,SSL_free> ssl{nullptr,SSL_free};
    void drain() {
        char bytes[8192];
        auto* out=SSL_get_wbio(ssl.get());
        while (BIO_ctrl_pending(out)>0) {
            const auto size=BIO_read(out,bytes,sizeof(bytes));
            require(size>0);
            device.write(bytes,size);
        }
    }
    template<class Operation> int perform(Operation op) {
        for (;;) {
            const int rc=op();
            const int error=rc<=0 ? SSL_get_error(ssl.get(),rc) : SSL_ERROR_NONE;
            drain();
            if (rc>0) return rc;
            require(error==SSL_ERROR_WANT_READ);
            char bytes[8192];
            const int n=device.read(bytes,sizeof(bytes));
            require(n>0 && BIO_write(SSL_get_rbio(ssl.get()),bytes,n)==n);
        }
    }
public:
    Session(Device& io,const Json& pin):device(io) {
        auto* ctx=context.get();
        require(ctx && SSL_CTX_set_min_proto_version(ctx,TLS1_3_VERSION)==1);
        SSL_CTX_set_session_cache_mode(ctx,SSL_SESS_CACHE_OFF);
        SSL_CTX_set_verify(ctx,SSL_VERIFY_PEER,nullptr);
        Pem ca(io.file("ca.pem")),cert(io.file("cert.pem")),key(io.file("key.pem"));
        auto root=ca.certificate(),leaf=cert.certificate();
        Handle<EVP_PKEY,EVP_PKEY_free> secret(PEM_read_bio_PrivateKey(key.bio.get(),nullptr,no_password,nullptr),EVP_PKEY_free);
        require(root && leaf && secret && fingerprint(leaf.get())==text(pin,"clientSha256") &&
                X509_STORE_add_cert(SSL_CTX_get_cert_store(ctx),root.get())==1 &&
                SSL_CTX_use_certificate(ctx,leaf.get())==1 && SSL_CTX_use_PrivateKey(ctx,secret.get())==1 &&
                SSL_CTX_check_private_key(ctx)==1);
        ssl.reset(SSL_new(ctx));
        const auto name=host(pin);
        require(ssl && SSL_set1_host(ssl.get(),name.c_str())==1 &&
                SSL_set_tlsext_host_name(ssl.get(),name.c_str())==1);
        SSL_set_hostflags(ssl.get(),X509_CHECK_FLAG_NO_WILDCARDS|X509_CHECK_FLAG_NEVER_CHECK_SUBJECT);
        Handle<BIO,BIO_free> in(BIO_new(BIO_s_mem()),BIO_free),out(BIO_new(BIO_s_mem()),BIO_free);
        require(in && out);
        SSL_set_bio(ssl.get(),in.release(),out.release());
        io.connect();
        perform([&]{return SSL_connect(ssl.get());});
        require(SSL_get_verify_result(ssl.get())==X509_V_OK && !SSL_session_reused(ssl.get()) &&
                fingerprint(SSL_get0_peer_certificate(ssl.get()))==text(pin,"serverSha256"));
    }
    Json exchange(const Json& message) {
        auto data=message.dump()+"\n";
        require(data.size()<=16384);
        const auto n=perform([&]{return SSL_write(ssl.get(),data.data(),static_cast<int>(data.size()));});
        require(n==static_cast<int>(data.size()));
        cleanse(data);
        data.clear();
        for (;;) {
            char c{};
            perform([&]{return SSL_read(ssl.get(),&c,1);});
            if (c=='\n') break;
            require(data.size()<16384);
            data.push_back(c);
        }
        auto result=lapilli::json::parse_strict(data,{{16384,512,6}});
        cleanse(data);
        return result;
    }
    std::string challenge(const Json& action,const std::string& nonce) const {
        constexpr char label[]="EXPORTER-Cernere-private-override-v1";
        unsigned char bound[32]{};
        require(SSL_export_keying_material(ssl.get(),bound,sizeof(bound),label,sizeof(label)-1,nullptr,0,0)==1);
        const auto exporter=to_hex({reinterpret_cast<const char*>(bound),sizeof(bound)});
        return base64url_encode(sha256_raw(Json::array({label,action,nonce,exporter}).dump()));
    }
};
}

void approve(Device& io,const std::string& service,const std::string& key,const std::string& revision) {
    const auto pin=lapilli::json::parse_strict(io.file("policy.json"),{{16384,512,6}});
    auto action=intent(pin,service,key,revision);
    const auto description=text(pin,"origin")+" / "+text(pin,"site")+" / "+text(pin,"source")+" / "+
        service+" / "+key+" / revision "+revision;
    const auto digest=io.digest(description);
    require(hex64(digest));
    action["valueSha256"]=digest;
    Session session(io,pin);
    const auto begin=session.exchange({{"service",service},{"key",key},{"revision",action.at("revision")},{"valueSha256",digest}});
    const auto id=text(begin,"id"),nonce=text(begin,"nonce"),jti=text(begin,"jti");
    require(begin.size()==4 && sha256_hex(id)==text(pin,"credentialSha256") && hex64(nonce) && jti.size()==36);
    action["jti"]=jti;
    const auto challenge=session.challenge(action,nonce);
    require(text(begin,"challenge")==challenge);
    const Json client={{"type","webauthn.get"},{"challenge",challenge},{"origin",pin.at("origin")},{"crossOrigin",false}};
    auto answer=session.exchange(io.assertion(text(pin,"rp"),id,client.dump()));
    auto& proof=answer.at("proof").get_ref<std::string&>();
    require(answer.size()==1 && proof.size()<=4096 && proof.starts_with("v4.public.") &&
            proof.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.")==proof.npos);
    cr::core::paseto::ConsumeOptions options;
    options.issuer="cernere";
    options.subject="owner";
    options.audience="excubitor";
    options.now_ms=cr::core::now_ms();
    const auto claims=cr::core::paseto::verify_claims(proof,base64_decode(text(pin,"public_key")).value(),options);
    for (const auto& [name,expected]:action.items()) require(claims.at(name)==expected);
    const auto end=cr::core::parse_iso8601(text(claims,"exp")).value();
    const auto start=cr::core::parse_iso8601(text(claims,"iat")).value();
    const auto& snapshot=claims.at("runtimeIssuer");
    require(end>cr::core::now_ms() && end>start && end-start<=45000 && snapshot.at("validUntil")==claims.at("exp") &&
            snapshot.at("revoked").is_array() && snapshot.at("keys").size()==1 &&
            snapshot.at("keys").at(0).at("kid")==pin.at("kid") &&
            snapshot.at("keys").at(0).at("public_key")==pin.at("public_key"));
    for (const auto& denied:snapshot.at("revoked")) require(denied.is_string() && denied!=jti);
    require(lapilli::json::parse_strict(io.file("policy.json"),{{16384,512,6}})==pin);
    io.deliver(proof);
    cleanse(proof);
}
}

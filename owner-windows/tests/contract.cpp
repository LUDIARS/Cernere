// Domain: authentication
#include "client.hpp"
#include <lapilli/crypto.hpp>
#include <cstdio>

int main() {
    using namespace owner;
    try {
        const Json pin={{"site","lab"},{"source","hq"},{"kid","test"},{"org","group"},{"owner","person"},
            {"origin","https://cr.example.test"},{"rp","example.test"},
            {"public_key",lapilli::crypto::base64_encode(std::string(32,'x'))},
            {"allow",{{"demo",{{"DEMO_PASSWORD","secret"}}},{"cernere",{{"CERNERE_IMAGE","image-id"}}}}},
            {"credentialSha256",std::string(64,'1')},{"serverSha256",std::string(64,'2')},{"clientSha256",std::string(64,'3')}};
        require(host(pin)=="cr.example.test");
        for (auto service:{"demo","cernere"}) {
            auto action=intent(pin,service,std::string_view(service)=="demo"?"DEMO_PASSWORD":"CERNERE_IMAGE","7");
            require(action.at("action")=="replace-private" && action.at("scope")==Json::array({"vault:manage"}) &&
                    action.at("amr")==Json::array({"webauthn-uv","mtls"}) && action.at("revision")==7);
        }
        auto refuse=[](const Json& p,const std::string& code,const std::string& key,const std::string& revision) {
            try { (void)intent(p,code,key,revision); } catch (...) { return; }
            require(false);
        };
        for (auto origin:{"http://cr.example.test","https://example.test.evil","https://badexample.test",
                          "https://*.example.test","https://cr.example.test/","https://user@cr.example.test"}) {
            auto copy=pin;
            copy["origin"]=origin;
            refuse(copy,"demo","DEMO_PASSWORD","7");
        }
        for (auto rev:{"0","07","-1","7x"}) refuse(pin,"demo","DEMO_PASSWORD",rev);
        refuse(pin,"demo","CERNERE_IMAGE","7");
        refuse(pin,"excubitor","DEMO_PASSWORD","7");
        auto copy=pin;
        copy["scope"]="settings:write";
        refuse(copy,"demo","DEMO_PASSWORD","7");
        std::puts("PASS two private services and 13 invalid origin, scope, revision and target cases");
        return 0;
    } catch (...) { return 1; }
}

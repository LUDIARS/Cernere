// Domain: authentication
#pragma once
#include "lapilli/json.hpp"
#include <openssl/ssl.h>
#include <memory>
#include <string>

namespace cr::approval {
using lapilli::Json;
void check(bool ok);
std::string field(const Json& object, const char* key);
Json policy(const std::string& directory);
void validate(const Json& pin, const Json& request);
Json target(const Json& pin, const Json& request);

class Channel {
    std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> context{nullptr, SSL_CTX_free};
    std::unique_ptr<SSL, decltype(&SSL_free)> tls{nullptr, SSL_free};
public:
    Channel(const std::string& directory, const Json& pin, bool server);
    void send(const Json& value);
    Json receive();
    std::string challenge(const Json& action, const std::string& nonce) const;
};

int issue(const std::string& directory);
Json assertion(const std::string& device, const std::string& rp, const std::string& credential, const std::string& data);
}

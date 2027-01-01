// Domain: authentication
#pragma once
#include <lapilli/json.hpp>
#include <string>
#include <string_view>

namespace owner {
using lapilli::Json;
void require(bool ok);
std::string text(const Json& object, const char* key);
struct Device {
    virtual ~Device() = default;
    // Material is read from the operator's protected profile only.
    virtual std::string file(const char* name) = 0;
    virtual std::string digest(const std::string& description) = 0;
    virtual void connect() = 0;
    virtual void write(const char* bytes, int size) = 0;
    virtual int read(char* bytes, int capacity) = 0;
    virtual Json assertion(const std::string& rp, const std::string& id, const std::string& client) = 0;
    virtual void deliver(const std::string& proof) = 0;
};
std::string host(const Json& pin);
Json intent(const Json& pin, const std::string& service, const std::string& key, const std::string& revision);
void approve(Device& device, const std::string& service, const std::string& key, const std::string& revision);
}

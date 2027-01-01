// Domain: authentication
// Test binary only. The test's registered software authenticator signs clientData.
// This is not a provider switch in the distributed client.
#include "app/private_channel.hpp"
#include <unistd.h>
namespace cr::approval {
Json assertion(const std::string&,const std::string&,const std::string&,const std::string& data) {
    const auto request=data+"\n";
    check(write(0,request.data(),request.size())==static_cast<ssize_t>(request.size()));
    std::string response;
    for (;;) {
        char ch{};
        check(read(0,&ch,1)==1 && response.size()<8192);
        if (ch=='\n') break;
        response.push_back(ch);
    }
    return lapilli::json::parse_strict(response);
}
}

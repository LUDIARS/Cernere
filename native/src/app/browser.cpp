// Domain: web-frontend
// The public listener shares the existing router, auth state and WS registries. No HTTP relay.
#include "app/browser.hpp"
#include "app/auth_http.hpp"
#include "lapilli/text.hpp"
#include "core/client_ip.hpp"
#include "lapilli/url.hpp"
#include <algorithm>
#include <boost/asio/post.hpp>
#include <set>

namespace cr::app::front {
using namespace std::literals;

bool browser_target(std::string_view target) {
    if (!target.starts_with('/') || target.starts_with("//") || target.size()>4096 || target.contains('#')) return false;
    for (std::size_t i=0; i<target.size(); ++i) {
        const auto c=static_cast<unsigned char>(target[i]);
        if (c<=32 || c==127 || c=='\\') return false;
        if (c=='%') {
            auto code=target.substr(i+1,2);
            if (code=="00" || code=="2F" || code=="2f" || code=="5C" || code=="5c") return false;
        }
    }
    auto url=lapilli::url::parse("http://localhost"+std::string(target));
    return url && url->pathname==target.substr(0,target.find('?'));
}

bool public_api(std::string_view path) {
    if (path=="/api/health") return false;
    for (auto prefix : {"/api"sv,"/auth"sv,"/ws/project"sv,"/.well-known"sv}) {
        if (path==prefix || (path.starts_with(prefix) && path[prefix.size()]=='/')) return true;
    }
    for (auto endpoint : {"/oidc/authorize","/oidc/token","/oidc/userinfo","/oidc/register",
                          "/oidc/introspect","/oidc/revoke","/oidc/mcp/refresh/challenge"})
        if (path==endpoint) return true;
    return false;
}

std::string embedding_policy(const Json& origins) {
    if (!origins.is_array()) throw std::runtime_error("missing origin list");
    std::string policy="frame-ancestors 'self'";
    std::set<std::string> used;
    for (const auto& value:origins) {
        const auto& origin=value.get_ref<const std::string&>();
        auto u=lapilli::url::parse(origin);
        if (!u || (u->protocol!="https:" && u->protocol!="http:") || u->origin()!=origin ||
            origin.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-.:[]/")!=std::string::npos)
            throw std::runtime_error("invalid origin");
        if (used.insert(origin).second) policy+=" "+origin;
    }
    return policy+"; object-src 'none'; base-uri 'self'";
}

namespace {
Response page(int status,std::string body,std::string type="text/plain; charset=utf-8",
              std::string policy="frame-ancestors 'none'",std::string cache="no-store") {
    auto r=Response::text(status,std::move(body),std::move(type));
    r.headers.emplace_back("Strict-Transport-Security","max-age=31536000");
    r.headers.emplace_back("Referrer-Policy","strict-origin-when-cross-origin");
    r.headers.emplace_back("X-Content-Type-Options","nosniff");
    r.headers.emplace_back("Content-Security-Policy",std::move(policy));
    r.headers.emplace_back("Cache-Control",std::move(cache));
    return r;
}

std::string policy_for(const Browser& site, ServerDeps deps) {
    std::lock_guard lock(site.mutex);
    if (std::chrono::steady_clock::now()>=site.expires) {
        AuthDeps auth{deps.db,deps.sessions,deps.config};
        auto reply=handle_auth_route(auth,"public/composite-origins","","",{});
        if (reply.status!=200) throw std::runtime_error("policy unavailable");
        site.policy=embedding_policy(reply.body.at("origins"));
        site.expires=std::chrono::steady_clock::now()+60s;
    }
    return site.policy;
}
}

void browser_request(const std::shared_ptr<const Browser>& site,const std::shared_ptr<WsServer::Impl>& server,
                     Request&& request,lapilli::http::Responder responder) {
    const auto& path=request.path;
    const auto& method=request.method;
    const bool bodyless=method=="GET" || method=="HEAD" || method=="DELETE" || method=="OPTIONS";
    if (!browser_target(request.target) || (bodyless && (!request.body.empty() || request.header("transfer-encoding")))) {
        responder.send(page(400,"Bad request"));
        return;
    }
    if (path=="/api/health" || path=="/health" ||
        (request.upgrade && path!="/auth" && path!="/auth/composite-ws" && path!="/ws/project")) {
        responder.send(page(404,"Not found"));
        return;
    }
    if (public_api(path)) {
        const auto forwarded=[](const auto& h) { return lapilli::text::ascii_iequals(h.first,"cf-connecting-ip"); };
        const auto count=std::count_if(request.headers.begin(),request.headers.end(),forwarded);
        if (count>1 || (count==1 && !core::normalize_ip(header_or_empty(request,"cf-connecting-ip"))))
            std::erase_if(request.headers,forwarded);
        // The existing client_ip resolver verifies the actual peer against trusted_proxies.
        handle_request(server,std::move(request),std::move(responder));
        return;
    }
    if (method!="GET" && method!="HEAD") {
        auto r=page(405,"Method not allowed");
        r.headers.emplace_back("Allow","GET, HEAD");
        responder.send(std::move(r));
        return;
    }
    boost::asio::post(server->pool(),[site,server,responder,path] {
        try {
            auto policy=policy_for(*site,server->deps);
            auto it=site->files.find(path);
            if (it==site->files.end() && !path.contains('%') && !path.substr(path.rfind('/')+1).contains('.'))
                it=site->files.find("/index.html");
            if (it==site->files.end()) {
                responder.send(page(404,"Not found","text/plain; charset=utf-8",policy));
                return;
            }
            const auto& asset=it->second;
            responder.send(page(200,asset.data,asset.type,policy,path=="/owner-config.js"?"no-store":"no-cache"));
        } catch (...) { responder.send(page(503,"Login embedding policy is temporarily unavailable")); }
    });
}
}

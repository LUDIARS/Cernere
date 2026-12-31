// Domain: authentication
// One invocation, one TLS connection, one intent, one assertion. No HTTP routes.
#include "app/private_channel.hpp"
#include "app/install_keys.hpp"
#include "app/oidc_keys.hpp"
#include "app/session_store.hpp"
#include "core/integer.hpp"
#include "core/time.hpp"
#include "core/webauthn.hpp"
#include "lapilli/crypto.hpp"
#include <chrono>
#include <csignal>
#include <cstdio>
#include <iostream>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

namespace cr::approval {
namespace {
using namespace lapilli::crypto;
using Clock=std::chrono::steady_clock;
struct Identity {
    std::string epoch, revision, credential, id, counter, cose;
    bool operator==(const Identity&) const = default;
};

// Same direct owner and active admin requirement as the Concordia ceremony.
// A fresh assertion and pinned client certificate replace a browser session.
Identity current(io::Database& db,const Json& pin) {
    const auto owner=field(pin,"owner");
    const auto rows=db.query(
        "SELECT u.auth_epoch,u.mfa_revision,p.credential_id,p.id,p.counter,encode(p.public_key,'hex') "
        "FROM users u JOIN organization_members m ON m.user_id=u.id JOIN passkeys p ON p.user_id=u.id "
        "WHERE u.id=$1 AND u.access_status='active' AND u.role='admin' AND m.organization_id=$2 AND m.role='owner' "
        "AND p.revoked_at IS NULL AND NOT EXISTS (SELECT 1 FROM account_federation_members fm "
        "JOIN account_federations f ON f.id=fm.federation_id WHERE fm.user_id=u.id AND f.primary_user_id<>u.id) "
        "FOR SHARE OF u,m,p",{owner,field(pin,"org")});
    for (const auto& row:rows.rows) {
        if (sha256_hex(row.at(2).value())==field(pin,"credentialSha256"))
            return {row.at(0).value(),row.at(1).value(),row.at(2).value(),row.at(3).value(),
                    row.at(4).value(),from_hex(row.at(5).value()).value()};
    }
    throw std::runtime_error("owner unavailable");
}

void event(io::Database& db,const Json& pin,const std::string& id,const char* kind,const Json& detail) {
    db.query("INSERT INTO security_events(id,user_id,kind,severity,detail) VALUES($1,$2,$3,'high',$4::jsonb)",
             {id,field(pin,"owner"),kind,detail.dump()});
}
void serve(const std::string& directory,const Json& pin,const app::Config& config,io::Database& db) {
    const auto& account=config.concordia_bind.value();
    const auto& signing=config.paseto.value();
    check(config.rp_id==field(pin,"rp") && config.frontend_url==field(pin,"origin") &&
          account.user==field(pin,"owner") && account.organization==field(pin,"org") &&
          account.site==field(pin,"site") && signing.kid==field(pin,"kid") &&
          base64_encode(signing.public_key)==field(pin,"public_key"));
    Channel channel(directory,pin,true);
    auto grant=target(pin,channel.receive());
    const auto jti=app::random_uuid();
    grant["jti"]=jti;
    const auto who=current(db,pin);
    const auto nonce=random_hex(32);
    const auto challenge=channel.challenge(grant,nonce);
    const auto deadline=Clock::now()+std::chrono::seconds(60);
    channel.send({{"nonce",nonce},{"jti",jti},{"challenge",challenge},{"id",who.credential}});
    const auto response=channel.receive();
    check(Clock::now()<deadline && response.size()==4 && response.at("id")==who.credential);
    const auto client=lapilli::json::parse_strict(base64url_decode(field(response.at("response"),"clientDataJSON")).value());
    check(client.size()==4 && client.at("crossOrigin")==false);
    const core::webauthn::Context context{challenge,config.rp_id,{config.frontend_url},{},false};
    const auto count=core::webauthn::assertion(response,context,who.cose,core::require_integer<std::int64_t>(who.counter));
    std::string token;
    db.transaction([&](io::Database& tx) {
        check(!tx.query("SELECT id FROM users WHERE id=$1 FOR UPDATE",{account.user}).empty());
        check(current(tx,pin)==who && policy(directory)==pin && Clock::now()<deadline);
        check(!tx.query("UPDATE passkeys SET counter=$1,last_used_at=now() WHERE id=$2 AND user_id=$3 "
                        "AND revoked_at IS NULL AND counter=$4 RETURNING id",
                        {std::to_string(count),who.id,account.user,who.counter}).empty());
        const auto now=core::now_ms();
        const auto expires=core::to_iso8601(now+45000);
        grant["iat"]=core::to_iso8601(now);
        grant["exp"]=expires;
        // Only still-live revoked JTIs belong in this operation's short snapshot.
        auto revoked=Json::array();
        const auto denied=tx.query("SELECT detail->>'grant' FROM security_events WHERE user_id=$1 "
            "AND kind='settings.private.revoked' AND created_at>now()-interval '2 minutes' LIMIT 33",{account.user});
        check(denied.size()<=32);
        for (const auto& row:denied.rows) {
            const auto& id=row.at(0).value();
            check(id!=jti && id.size()==36);
            revoked.push_back(id);
        }
        grant["runtimeIssuer"]={{"validUntil",expires},{"revoked",revoked},
            {"keys",Json::array({Json{{"kid",signing.kid},{"public_key",field(pin,"public_key")}}})}};
        event(tx,pin,jti,"settings.private.issued",{{"action","replace-private"},{"service",grant.at("service")},
              {"key",grant.at("key")},{"revision",grant.at("revision")},{"site",account.site},{"expires",expires}});
        token=core::paseto::sign(signing,grant);
        check(token.size()<=4096 && Clock::now()<deadline);
    });
    // Never release a credential before the durable audit and counter commit.
    channel.send({{"proof",token}});
    cleanse(token);
}
}

int issue(const std::string& directory) {
    try {
        const rlimit limit{0,0};
        check(!setrlimit(RLIMIT_CORE,&limit));
        // This command has no log output from the general config / OIDC loaders.
        std::cout.setstate(std::ios::badbit);
        std::cerr.setstate(std::ios::badbit);
        umask(0077);
        std::signal(SIGPIPE,SIG_IGN);
        alarm(150);
        const auto pin=policy(directory);
        const auto env=core::process_env();
        check(app::key_mode(env)!=app::KeyMode::legacy);
        const auto config=app::startup_config(env);
        io::PgSession db(config.database_url);
        app::check_key_references(config,db);
        if (app::key_mode(env)==app::KeyMode::local)
            check(app::OidcKeys::load(db,config,true).enabled());
        try {
            serve(directory,pin,config,db);
        } catch (...) {
            try {
                if (config.concordia_bind && config.concordia_bind->user==field(pin,"owner"))
                    event(db,pin,app::random_uuid(),"settings.private.denied",{{"action","replace-private"}});
            } catch (...) {}
            throw;
        }
        return 0;
    } catch (...) {
        std::fputs("Private approval not confirmed. Check the audit before retrying.\n",stderr);
        return 1;
    }
}
}

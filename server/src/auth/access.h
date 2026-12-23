#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "auth/jwt.h"

namespace tqtr {

struct AccessConfig {
    std::string team_domain;                // e.g. "team.cloudflareaccess.com"
    std::vector<std::string> api_audiences;  // AUD of the tqtr-api Access app
    std::vector<std::string> web_audiences;  // AUD of the tqtr web Access app (proxy path)
    std::string service_token_id;           // common_name of the proxy's service token; empty = no proxy path
};

struct AccessIdentity {
    std::string email;
    int64_t expires_at_s = 0;  // earliest `exp` of the assertions that authenticated the caller
};

// Resolves the caller's email from Cloudflare Access assertions (docs/DESIGN.md section 2).
// Throws ApiError(401) on any failure.
class AccessAuthenticator {
public:
    AccessAuthenticator(AccessConfig config, KeyStore& keys);

    AccessIdentity identify(const std::string& api_assertion, const std::string& user_assertion, int64_t now_s) const;
    std::string authenticate(const std::string& api_assertion, const std::string& user_assertion, int64_t now_s) const {
        return identify(api_assertion, user_assertion, now_s).email;
    }

    static std::string normalize_team_domain(const std::string& raw);

private:
    AccessConfig config_;
    KeyStore& keys_;
    JwtExpectations api_expect_;
    JwtExpectations web_expect_;
};

}  // namespace tqtr

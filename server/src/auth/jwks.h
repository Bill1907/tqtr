#pragma once

#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>

#include "auth/jwt.h"

namespace tqtr {

// Parses a JWKS document; keeps RSA keys that have a kid.
std::map<std::string, PublicKey> parse_jwks(const std::string& body);

// Caches Cloudflare Access signing keys. Unknown kids trigger a re-fetch at most once per cooldown,
// so forged tokens cannot turn into a fetch storm. No rotation schedule is assumed.
class JwksKeyStore : public KeyStore {
public:
    using Fetcher = std::function<std::optional<std::string>()>;

    explicit JwksKeyStore(Fetcher fetcher, std::chrono::seconds cooldown = std::chrono::seconds(30));

    PublicKey find(const std::string& kid) override;
    void refresh_if_allowed() override;

private:
    void fetch_locked();

    Fetcher fetcher_;
    std::chrono::seconds cooldown_;
    std::mutex mu_;
    std::map<std::string, PublicKey> keys_;
    std::optional<std::chrono::steady_clock::time_point> last_fetch_;
};

}  // namespace tqtr

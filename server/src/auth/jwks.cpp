#include "auth/jwks.h"

#include <nlohmann/json.hpp>

#include "util/log.h"

namespace tqtr {

std::map<std::string, PublicKey> parse_jwks(const std::string& body) {
    std::map<std::string, PublicKey> out;
    const auto doc = nlohmann::json::parse(body, nullptr, false);
    if (doc.is_discarded() || !doc.is_object() || !doc.contains("keys") || !doc["keys"].is_array()) return out;
    for (const auto& k : doc["keys"]) {
        if (!k.is_object() || k.value("kty", "") != "RSA") continue;
        const std::string kid = k.value("kid", "");
        const std::string n = k.value("n", "");
        const std::string e = k.value("e", "");
        if (kid.empty() || n.empty() || e.empty()) continue;
        if (auto key = rsa_public_key_from_jwk(n, e)) out.emplace(kid, std::move(key));
    }
    return out;
}

JwksKeyStore::JwksKeyStore(Fetcher fetcher, std::chrono::seconds cooldown)
    : fetcher_(std::move(fetcher)), cooldown_(cooldown) {}

PublicKey JwksKeyStore::find(const std::string& kid) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!last_fetch_) fetch_locked();
    const auto it = keys_.find(kid);
    return it == keys_.end() ? nullptr : it->second;
}

void JwksKeyStore::refresh_if_allowed() {
    std::lock_guard<std::mutex> lock(mu_);
    if (last_fetch_ && std::chrono::steady_clock::now() - *last_fetch_ < cooldown_) return;
    fetch_locked();
}

void JwksKeyStore::fetch_locked() {
    last_fetch_ = std::chrono::steady_clock::now();
    const auto body = fetcher_();
    if (!body) {
        log_warn("JWKS fetch failed; keeping cached keys");
        return;
    }
    auto parsed = parse_jwks(*body);
    if (parsed.empty()) {
        log_warn("JWKS document had no usable RSA keys; keeping cached keys");
        return;
    }
    keys_ = std::move(parsed);
}

}  // namespace tqtr

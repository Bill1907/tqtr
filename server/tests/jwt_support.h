#pragma once

// Keys and signed tokens for tests that need an authenticated caller.

#include <map>
#include <memory>
#include <string>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include "auth/jwt.h"
#include "util/base64.h"

namespace tq_test {

inline tqtr::PublicKey make_rsa() {
    EVP_PKEY* k = EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", static_cast<size_t>(2048));
    return tqtr::PublicKey(k, EVP_PKEY_free);
}

inline std::string sign_rs256(EVP_PKEY* key, const std::string& data) {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> md(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    EVP_DigestSignInit(md.get(), nullptr, EVP_sha256(), nullptr, key);
    std::size_t len = 0;
    EVP_DigestSign(md.get(), nullptr, &len, reinterpret_cast<const unsigned char*>(data.data()), data.size());
    std::string sig(len, '\0');
    EVP_DigestSign(md.get(), reinterpret_cast<unsigned char*>(sig.data()), &len,
                   reinterpret_cast<const unsigned char*>(data.data()), data.size());
    sig.resize(len);
    return sig;
}

inline std::string make_token(EVP_PKEY* key, const nlohmann::json& header, const nlohmann::json& payload) {
    const std::string signing =
        tqtr::base64url_encode(header.dump()) + "." + tqtr::base64url_encode(payload.dump());
    return signing + "." + tqtr::base64url_encode(sign_rs256(key, signing));
}

inline nlohmann::json header_for(const std::string& kid) { return {{"alg", "RS256"}, {"kid", kid}, {"typ", "JWT"}}; }

class StaticKeys : public tqtr::KeyStore {
public:
    std::map<std::string, tqtr::PublicKey> keys;
    int refreshes = 0;
    tqtr::PublicKey find(const std::string& kid) override {
        const auto it = keys.find(kid);
        return it == keys.end() ? nullptr : it->second;
    }
    void refresh_if_allowed() override { ++refreshes; }
};

}  // namespace tq_test

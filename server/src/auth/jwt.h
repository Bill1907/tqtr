#pragma once

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

namespace tqtr {

using PublicKey = std::shared_ptr<EVP_PKEY>;

// RSA public key from JWK `n`/`e` (base64url). Returns nullptr on malformed input.
PublicKey rsa_public_key_from_jwk(std::string_view n_b64url, std::string_view e_b64url);

class KeyStore {
public:
    virtual ~KeyStore() = default;
    virtual PublicKey find(const std::string& kid) = 0;
    // Re-fetch keys if the implementation allows it right now (rate limited against forged kids).
    virtual void refresh_if_allowed() = 0;
};

class JwtError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct JwtExpectations {
    std::string issuer;
    std::vector<std::string> audiences;  // token `aud` must contain at least one of these
    int64_t leeway_s = 30;
};

// Verifies an RS256 JWT: header alg/kid, signature, iss, aud, exp (required), nbf (optional).
// Returns the payload or throws JwtError.
nlohmann::json verify_jwt(std::string_view token, KeyStore& keys, const JwtExpectations& expect, int64_t now_s);

}  // namespace tqtr

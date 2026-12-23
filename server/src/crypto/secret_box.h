#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace tqtr {

// AES-256-GCM with a random 96-bit IV and 128-bit tag. Sealed form: base64(iv || ciphertext || tag).
// The AAD binds a ciphertext to its purpose and owner (e.g. "secret:<email>"), so a row copied to
// another user fails to open.
class SecretBox {
public:
    explicit SecretBox(std::string key);  // throws std::invalid_argument unless exactly 32 bytes
    static SecretBox from_base64(std::string_view key_b64);

    std::string seal(std::string_view plaintext, std::string_view aad) const;
    std::optional<std::string> open(std::string_view sealed, std::string_view aad) const;

private:
    std::string key_;
};

}  // namespace tqtr

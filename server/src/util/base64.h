#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace tqtr {

// Standard alphabet with padding.
std::string base64_encode(std::string_view bytes);
// URL-safe alphabet without padding (JWT segments).
std::string base64url_encode(std::string_view bytes);
// Accepts both alphabets, padding optional. Returns nullopt on any invalid input.
std::optional<std::string> base64_decode(std::string_view text);

}  // namespace tqtr

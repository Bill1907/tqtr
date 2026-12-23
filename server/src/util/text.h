#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace tqtr {

std::string to_lower(std::string_view s);
std::string to_upper(std::string_view s);
std::string trim(std::string_view s);
std::vector<std::string> split_csv(std::string_view s);
bool starts_with(std::string_view s, std::string_view prefix);
std::string url_encode(std::string_view s);

// Strict non-negative decimal: digits with optional fractional part ("12", "0.5", "55.12").
struct Decimal {
    std::string text;       // canonical text (no leading '+', no surrounding spaces)
    int fraction_digits = 0;
    double value = 0.0;
    bool is_integer = true;  // fractional part absent or all zeros
};
std::optional<Decimal> parse_decimal(std::string_view s);
// Accepts JSON number or string; numbers are rendered without float noise (%.10g).
std::optional<Decimal> decimal_from_json(const nlohmann::json& v);

// Toss returns decimals as strings; missing/null/unparsable -> fallback.
double json_num(const nlohmann::json& obj, const char* key, double fallback = 0.0);
std::optional<double> json_opt_num(const nlohmann::json& obj, const char* key);
std::string json_str(const nlohmann::json& obj, const char* key);
std::optional<std::string> json_opt_str(const nlohmann::json& obj, const char* key);

std::string mask_middle(std::string_view s);
std::string uuid_v4();

}  // namespace tqtr

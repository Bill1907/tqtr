#include "util/text.h"

#include <array>
#include <cctype>
#include <cstdio>
#include <stdexcept>

#include <openssl/rand.h>

namespace tqtr {

std::string to_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string to_upper(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

std::string trim(std::string_view s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return std::string(s.substr(b, e - b));
}

std::vector<std::string> split_csv(std::string_view s) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= s.size()) {
        const std::size_t comma = s.find(',', start);
        const std::size_t end = comma == std::string_view::npos ? s.size() : comma;
        std::string item = trim(s.substr(start, end - start));
        if (!item.empty()) out.push_back(std::move(item));
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    return out;
}

bool starts_with(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

std::string url_encode(std::string_view s) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 15]);
        }
    }
    return out;
}

std::optional<Decimal> parse_decimal(std::string_view raw) {
    const std::string s = trim(raw);
    if (s.empty() || s.size() > 30) return std::nullopt;
    std::size_t i = 0;
    std::size_t int_digits = 0;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
        ++i;
        ++int_digits;
    }
    if (int_digits == 0) return std::nullopt;
    Decimal d;
    if (i < s.size()) {
        if (s[i] != '.') return std::nullopt;
        ++i;
        const std::size_t frac_start = i;
        while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
        if (i != s.size() || i == frac_start) return std::nullopt;
        // Trailing zeros do not add precision ("55.10" == "55.1").
        std::size_t frac_end = s.size();
        while (frac_end > frac_start && s[frac_end - 1] == '0') --frac_end;
        d.fraction_digits = static_cast<int>(frac_end - frac_start);
        d.is_integer = d.fraction_digits == 0;
        d.text = d.is_integer ? s.substr(0, frac_start - 1) : s.substr(0, frac_end);
    } else {
        d.text = s;
    }
    // Strip redundant leading zeros ("007" -> "7", keep "0.5").
    std::size_t lead = 0;
    while (lead + 1 < d.text.size() && d.text[lead] == '0' && d.text[lead + 1] != '.') ++lead;
    d.text.erase(0, lead);
    try {
        d.value = std::stod(d.text);
    } catch (const std::exception&) {
        return std::nullopt;
    }
    return d;
}

std::optional<Decimal> decimal_from_json(const nlohmann::json& v) {
    if (v.is_string()) return parse_decimal(v.get<std::string>());
    if (v.is_number()) {
        const double x = v.get<double>();
        if (!(x >= 0)) return std::nullopt;
        std::array<char, 64> buf{};
        std::snprintf(buf.data(), buf.size(), "%.10g", x);
        return parse_decimal(buf.data());
    }
    return std::nullopt;
}

double json_num(const nlohmann::json& obj, const char* key, double fallback) {
    return json_opt_num(obj, key).value_or(fallback);
}

std::optional<double> json_opt_num(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object()) return std::nullopt;
    const auto it = obj.find(key);
    if (it == obj.end() || it->is_null()) return std::nullopt;
    if (it->is_number()) return it->get<double>();
    if (it->is_string()) {
        try {
            std::size_t used = 0;
            const std::string s = it->get<std::string>();
            const double v = std::stod(s, &used);
            if (used == 0) return std::nullopt;
            return v;
        } catch (const std::exception&) {
            return std::nullopt;
        }
    }
    return std::nullopt;
}

std::string json_str(const nlohmann::json& obj, const char* key) {
    return json_opt_str(obj, key).value_or(std::string());
}

std::optional<std::string> json_opt_str(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object()) return std::nullopt;
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_string()) return std::nullopt;
    return it->get<std::string>();
}

std::string mask_middle(std::string_view s) {
    if (s.size() <= 8) return std::string(s.size() == 0 ? 0 : 4, '*');
    return std::string(s.substr(0, 4)) + "****" + std::string(s.substr(s.size() - 4));
}

std::string uuid_v4() {
    std::array<unsigned char, 16> b{};
    if (RAND_bytes(b.data(), static_cast<int>(b.size())) != 1) {
        throw std::runtime_error("RAND_bytes failed");
    }
    b[6] = static_cast<unsigned char>((b[6] & 0x0F) | 0x40);
    b[8] = static_cast<unsigned char>((b[8] & 0x3F) | 0x80);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(36);
    for (std::size_t i = 0; i < b.size(); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out.push_back('-');
        out.push_back(kHex[b[i] >> 4]);
        out.push_back(kHex[b[i] & 15]);
    }
    return out;
}

}  // namespace tqtr

#include "util/time.h"

#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>

namespace tqtr {
namespace {

struct Civil {
    int64_t y;
    unsigned m;
    unsigned d;
};

Civil civil_from_days(int64_t z) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const auto doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t y = static_cast<int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned d = doy - (153 * mp + 2) / 5 + 1;
    const unsigned m = mp < 10 ? mp + 3 : mp - 9;
    return {y + (m <= 2), m, d};
}

int64_t floor_div(int64_t a, int64_t b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0))); }

bool read_digits(std::string_view s, std::size_t& pos, std::size_t n, int& out) {
    if (pos + n > s.size()) return false;
    int v = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const char c = s[pos + i];
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
        v = v * 10 + (c - '0');
    }
    pos += n;
    out = v;
    return true;
}

bool expect(std::string_view s, std::size_t& pos, char c) {
    if (pos >= s.size() || s[pos] != c) return false;
    ++pos;
    return true;
}

struct ParsedDate {
    int y = 0, mo = 0, d = 0;
};

bool parse_date_part(std::string_view s, std::size_t& pos, ParsedDate& out) {
    return read_digits(s, pos, 4, out.y) && expect(s, pos, '-') && read_digits(s, pos, 2, out.mo) &&
           expect(s, pos, '-') && read_digits(s, pos, 2, out.d) && out.mo >= 1 && out.mo <= 12 && out.d >= 1 &&
           out.d <= 31;
}

}  // namespace

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

int64_t now_s() { return now_ms() / 1000; }

int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const auto yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

std::optional<int64_t> parse_iso8601_ms(std::string_view s) {
    std::size_t pos = 0;
    ParsedDate date;
    if (!parse_date_part(s, pos, date)) return std::nullopt;
    int hh = 0, mi = 0, ss = 0;
    int64_t ms = 0;
    if (pos < s.size() && (s[pos] == 'T' || s[pos] == ' ')) {
        ++pos;
        if (!read_digits(s, pos, 2, hh) || !expect(s, pos, ':') || !read_digits(s, pos, 2, mi)) return std::nullopt;
        if (pos < s.size() && s[pos] == ':') {
            ++pos;
            if (!read_digits(s, pos, 2, ss)) return std::nullopt;
            if (pos < s.size() && (s[pos] == '.' || s[pos] == ',')) {
                ++pos;
                int64_t scale = 100;
                const std::size_t start = pos;
                while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) {
                    ms += (s[pos] - '0') * scale;
                    scale /= 10;
                    ++pos;
                }
                if (pos == start) return std::nullopt;
            }
        }
    }
    int64_t offset_min = 0;
    if (pos < s.size()) {
        const char c = s[pos];
        if (c == 'Z' || c == 'z') {
            ++pos;
        } else if (c == '+' || c == '-') {
            ++pos;
            int oh = 0, om = 0;
            if (!read_digits(s, pos, 2, oh)) return std::nullopt;
            if (pos < s.size() && s[pos] == ':') ++pos;
            if (!read_digits(s, pos, 2, om)) return std::nullopt;
            offset_min = (oh * 60 + om) * (c == '-' ? -1 : 1);
        } else {
            return std::nullopt;
        }
    }
    if (pos != s.size() || hh > 23 || mi > 59 || ss > 60) return std::nullopt;
    const int64_t days = days_from_civil(date.y, static_cast<unsigned>(date.mo), static_cast<unsigned>(date.d));
    const int64_t secs = days * 86400 + hh * 3600 + mi * 60 + ss - offset_min * 60;
    return secs * 1000 + ms;
}

std::optional<int64_t> iso_date_epoch_s(std::string_view s) {
    std::size_t pos = 0;
    ParsedDate date;
    if (!parse_date_part(s, pos, date)) return std::nullopt;
    return days_from_civil(date.y, static_cast<unsigned>(date.mo), static_cast<unsigned>(date.d)) * 86400;
}

std::string kst_date(int64_t epoch_ms) {
    const Civil c = civil_from_days(floor_div(epoch_ms + kKstOffsetMs, 86400000));
    std::array<char, 16> buf{};
    std::snprintf(buf.data(), buf.size(), "%04lld-%02u-%02u", static_cast<long long>(c.y), c.m, c.d);
    return buf.data();
}

std::string kst_month(int64_t epoch_ms) { return kst_date(epoch_ms).substr(0, 7); }

int kst_minute_of_day(int64_t epoch_ms) {
    const int64_t local = epoch_ms + kKstOffsetMs;
    const int64_t ms_of_day = local - floor_div(local, 86400000) * 86400000;
    return static_cast<int>(ms_of_day / 60000);
}

std::string utc_iso(int64_t epoch_ms) {
    const int64_t days = floor_div(epoch_ms, 86400000);
    const Civil c = civil_from_days(days);
    const int64_t rem = epoch_ms - days * 86400000;
    std::array<char, 32> buf{};
    std::snprintf(buf.data(), buf.size(), "%04lld-%02u-%02uT%02lld:%02lld:%02lldZ", static_cast<long long>(c.y), c.m,
                  c.d, static_cast<long long>(rem / 3600000), static_cast<long long>(rem / 60000 % 60),
                  static_cast<long long>(rem / 1000 % 60));
    return buf.data();
}

}  // namespace tqtr

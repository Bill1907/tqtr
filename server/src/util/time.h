#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace tqtr {

int64_t now_ms();
int64_t now_s();

// Days since 1970-01-01 for a proleptic Gregorian date.
int64_t days_from_civil(int64_t y, unsigned m, unsigned d);

// ISO 8601: YYYY-MM-DD[THH:MM[:SS[.fraction]]][Z|+HH:MM|-HH:MM|+HHMM]. No offset means UTC.
std::optional<int64_t> parse_iso8601_ms(std::string_view s);
// The calendar date written in an ISO timestamp, as epoch seconds of that date at 00:00 UTC.
std::optional<int64_t> iso_date_epoch_s(std::string_view s);

constexpr int64_t kKstOffsetMs = 9LL * 3600 * 1000;
std::string kst_date(int64_t epoch_ms);    // YYYY-MM-DD
std::string kst_month(int64_t epoch_ms);   // YYYY-MM
int kst_minute_of_day(int64_t epoch_ms);   // 0..1439
std::string utc_iso(int64_t epoch_ms);     // for logs

}  // namespace tqtr

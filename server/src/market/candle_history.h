#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "market/candle.h"
#include "market/candle_cache.h"
#include "util/time.h"

namespace tqtr {

struct CandleQuery {
    std::string symbol;
    std::string interval;           // 1m, 5m, 1h or 1d
    std::optional<int64_t> before;  // epoch seconds, exclusive; unset: up to now
    std::size_t count = 200;
};

struct CandlePage {
    std::vector<Candle> candles;  // ascending
    bool more = false;            // there are older ones
    int64_t revision = 0;         // pages of different revisions do not fit together: past prices changed in between
};

struct HistoryLimits {
    // One call stops asking Toss for more after this and returns what it has.
    int max_requests = 10;
    std::chrono::milliseconds max_time{8000};
    // Each call holds an HTTP worker thread while it waits for Toss. Only a few may, so that slow charts cannot take
    // the threads that orders and the kill switch need. Calls beyond these numbers fail with 503.
    int max_running = 4;
    int max_waiting = 12;
    std::chrono::milliseconds max_wait{5000};
    // Stored bars are compared with Toss again after this long, because an adjustment changes them without notice.
    std::chrono::seconds recheck_after{3600};
};

// Candle history of any length for the chart: takes finished bars from the user's cache, asks Toss for the rest and
// builds 5m and 1h bars from 1m bars.
class CandleHistory {
public:
    // Whose bars to load. Throws ApiError for a user without credentials, who gets no stored bars either. It is asked
    // only when the call is one of the running ones, because it waits while a token is being issued.
    using Owner = std::function<CacheOwner()>;
    // GET /api/v1/candles of one symbol: `interval` 1m or 1d, `before` ISO 8601 (inclusive) or empty for the newest page.
    using Fetch = std::function<nlohmann::json(const std::string& interval, const std::string& before)>;

    explicit CandleHistory(CandleCache& cache, HistoryLimits limits = {}, std::function<int64_t()> clock_ms = now_ms);

    // Returns whole bars only: the oldest one never lacks minutes that Toss has. Throws ApiError when nothing could be
    // received; a failure after that shortens the page.
    CandlePage load(const CandleQuery& query, const Owner& owner, const Fetch& fetch);

    // Call after the user's Toss credentials were replaced or deleted.
    void forget(const std::string& user) { cache_.forget(user); }

private:
    struct Interval;
    struct Budget;
    class Slot;

    // nullopt: start over, because the bars gathered so far may not fit together. Clears `use_cache` when that is to
    // happen without the cache, and never returns nullopt without it.
    std::optional<CandlePage> collect(const CandleQuery& query, const CacheOwner& owner, const Interval& interval,
                                      const Fetch& fetch, Budget& budget, bool& use_cache);

    CandleCache& cache_;
    HistoryLimits limits_;
    std::function<int64_t()> clock_ms_;

    std::mutex mu_;
    std::condition_variable freed_;
    int running_ = 0;
    int waiting_ = 0;
};

}  // namespace tqtr

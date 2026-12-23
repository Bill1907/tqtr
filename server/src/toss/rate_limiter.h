#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>

namespace tqtr {

enum class RateGroup { Auth, Account, Asset, Order, OrderHistory, OrderInfo, MarketData, MarketDataChart };

// Per-client token buckets mirroring Toss's documented per-second limits (overview.md "Rate Limits").
class RateLimiter {
public:
    using WallClock = std::function<int64_t()>;  // epoch ms, for the KST peak window

    explicit RateLimiter(WallClock wall_ms = {});

    // Takes one token, waiting up to max_wait. Returns false if none became available in time.
    bool acquire(RateGroup group, std::chrono::milliseconds max_wait);

    static double limit_per_second(RateGroup group, int64_t wall_ms);

private:
    struct Bucket {
        double tokens = 0;
        std::chrono::steady_clock::time_point last;
        bool initialized = false;
    };

    WallClock wall_ms_;
    std::mutex mu_;
    std::map<RateGroup, Bucket> buckets_;
};

}  // namespace tqtr

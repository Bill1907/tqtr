#include "toss/rate_limiter.h"

#include <algorithm>
#include <thread>

#include "util/time.h"

namespace tqtr {

RateLimiter::RateLimiter(WallClock wall_ms) : wall_ms_(wall_ms ? std::move(wall_ms) : WallClock(now_ms)) {}

double RateLimiter::limit_per_second(RateGroup group, int64_t wall_ms) {
    switch (group) {
        case RateGroup::Auth: return 5;
        case RateGroup::Account: return 1;
        case RateGroup::Asset: return 5;
        case RateGroup::Order: return 10;
        case RateGroup::OrderHistory: return 5;
        case RateGroup::OrderInfo: {
            const int minute = kst_minute_of_day(wall_ms);
            return (minute >= 9 * 60 && minute < 9 * 60 + 10) ? 3 : 6;
        }
        case RateGroup::MarketData: return 15;
        case RateGroup::MarketDataChart: return 20;
    }
    return 1;
}

bool RateLimiter::acquire(RateGroup group, std::chrono::milliseconds max_wait) {
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + max_wait;
    while (true) {
        std::chrono::duration<double> wait{};
        {
            std::lock_guard<std::mutex> lock(mu_);
            const double rate = limit_per_second(group, wall_ms_());
            Bucket& b = buckets_[group];
            const auto now = Clock::now();
            if (!b.initialized) {
                b.tokens = rate;
                b.last = now;
                b.initialized = true;
            }
            const double elapsed = std::chrono::duration<double>(now - b.last).count();
            b.tokens = std::min(rate, b.tokens + elapsed * rate);
            b.last = now;
            if (b.tokens >= 1.0) {
                b.tokens -= 1.0;
                return true;
            }
            wait = std::chrono::duration<double>((1.0 - b.tokens) / rate);
            if (now + std::chrono::duration_cast<Clock::duration>(wait) > deadline) return false;
        }
        std::this_thread::sleep_for(wait);
    }
}

}  // namespace tqtr

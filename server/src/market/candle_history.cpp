#include "market/candle_history.h"

#include <algorithm>

#include "api_error.h"
#include "toss/normalize.h"
#include "util/log.h"
#include "util/text.h"

namespace tqtr {
namespace {

using SteadyClock = std::chrono::steady_clock;

int64_t floor_to(int64_t time, int64_t size) { return time - time % size; }

// Bars gathered from the newest to the oldest.
class Collected {
public:
    explicit Collected(int64_t bucket) : bucket_(bucket) {}

    void add(const Candle& c) {
        const int64_t bucket = floor_to(c.time, bucket_);
        if (bars_.empty() || bucket != oldest_bucket_) {
            ++buckets_;
            oldest_bucket_ = bucket;
        }
        bars_.push_back(c);
    }

    int64_t oldest() const { return bars_.back().time; }

    // Buckets that cannot gain older bars. The oldest one can until the bar at its start is known.
    std::size_t whole() const { return buckets_ - (oldest_is_open() ? 1 : 0); }

    // The newest `count` buckets, ascending. `more`: there are older bars; set as well when older buckets are left out.
    std::vector<Candle> merge(std::size_t count, bool& more) const {
        std::vector<Candle> out;
        out.reserve(buckets_);
        for (auto it = bars_.rbegin(); it != bars_.rend(); ++it) {
            const int64_t bucket = floor_to(it->time, bucket_);
            if (out.empty() || out.back().time != bucket) {
                out.push_back(*it);
                out.back().time = bucket;
                continue;
            }
            Candle& c = out.back();
            c.high = std::max(c.high, it->high);
            c.low = std::min(c.low, it->low);
            c.close = it->close;
            c.volume += it->volume;
        }
        std::size_t skip = more && oldest_is_open() ? 1 : 0;
        if (out.size() - skip > count) {
            skip = out.size() - count;
            more = true;
        }
        out.erase(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(skip));
        return out;
    }

private:
    bool oldest_is_open() const { return !bars_.empty() && bars_.back().time != oldest_bucket_; }

    int64_t bucket_;
    std::vector<Candle> bars_;
    std::size_t buckets_ = 0;
    int64_t oldest_bucket_ = 0;
};

struct TossPage {
    std::vector<Candle> bars;  // ascending
    bool first = false;        // Toss has nothing older
};

}  // namespace

struct CandleHistory::Interval {
    const char* base;  // Toss interval it is built from
    int64_t step;      // of the base, seconds
    int64_t bucket;    // seconds
    int64_t settle;    // how long after its end a base bar may still change (late trades, official closing prices)

    static Interval of(const std::string& name) {
        if (name == "1m") return {"1m", 60, 60, 600};
        if (name == "5m") return {"1m", 60, 300, 600};
        if (name == "1h") return {"1m", 60, 3600, 600};
        // The US trading date ends at 20:00 New York time, an hour into the next UTC day at the latest.
        if (name == "1d") return {"1d", 86400, 86400, 86400};
        throw ApiError(400, "bad-request", "interval은 1m, 5m, 1h, 1d 중 하나여야 합니다.");
    }

    // `before` of a Toss page whose newest bar is the one that starts at `last`. Minute bars carry their end time.
    // Daily bars carry local midnight; noon UTC lies between two of them in New York as well as in Seoul.
    std::string page_until(int64_t last) const { return utc_iso((last + (step == 60 ? 60 : 43200)) * 1000); }
};

struct CandleHistory::Budget {
    int requests;
    SteadyClock::time_point deadline;

    bool spent() const { return requests <= 0 || SteadyClock::now() >= deadline; }
};

class CandleHistory::Slot {
public:
    explicit Slot(CandleHistory& history) : h_(history) {
        const auto busy = [] { return ApiError(503, "busy", "차트 요청이 밀려 있습니다. 잠시 후 다시 시도해 주세요."); };
        std::unique_lock<std::mutex> lock(h_.mu_);
        if (h_.running_ >= h_.limits_.max_running) {
            if (h_.waiting_ >= h_.limits_.max_waiting) throw busy();
            ++h_.waiting_;
            const bool freed =
                h_.freed_.wait_for(lock, h_.limits_.max_wait, [this] { return h_.running_ < h_.limits_.max_running; });
            --h_.waiting_;
            if (!freed) throw busy();
        }
        ++h_.running_;
    }
    ~Slot() {
        {
            std::lock_guard<std::mutex> lock(h_.mu_);
            --h_.running_;
        }
        h_.freed_.notify_one();
    }
    Slot(const Slot&) = delete;
    Slot& operator=(const Slot&) = delete;

private:
    CandleHistory& h_;
};

CandleHistory::CandleHistory(CandleCache& cache, HistoryLimits limits, std::function<int64_t()> clock_ms)
    : cache_(cache), limits_(limits), clock_ms_(std::move(clock_ms)) {}

CandlePage CandleHistory::load(const CandleQuery& query, const Owner& owner_of_request, const Fetch& fetch) {
    const Interval interval = Interval::of(query.interval);
    const Slot slot(*this);
    Budget budget{limits_.max_requests, SteadyClock::now() + limits_.max_time};
    const CacheOwner owner = owner_of_request();
    bool use_cache = true;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (auto page = collect(query, owner, interval, fetch, budget, use_cache)) return std::move(*page);
    }
    // Toss keeps changing its answer; it is still better than none.
    use_cache = false;
    return collect(query, owner, interval, fetch, budget, use_cache).value();
}

std::optional<CandlePage> CandleHistory::collect(const CandleQuery& query, const CacheOwner& owner,
                                                 const Interval& interval, const Fetch& fetch, Budget& budget,
                                                 bool& use_cache) {
    const BarSeries series{owner, query.symbol, interval.base};
    const int64_t revision = cache_.revision(owner, query.symbol);
    const int64_t now_ms = clock_ms_();
    const int64_t newest_final = now_ms / 1000 - interval.step - interval.settle;  // latest start of an unchanging bar
    const std::chrono::milliseconds recheck_after = limits_.recheck_after;
    int64_t checked_since = now_ms - recheck_after.count();

    Collected got(interval.bucket);
    bool more = true;
    // Every wanted bar from here on is in `got`. Unset until the newest page is received.
    std::optional<int64_t> end;
    if (query.before) end = floor_to(*query.before, interval.bucket);

    // The page ends with the bar at `last` although that one is already known: comparing it with the stored one shows
    // whether both sides are adjusted alike.
    const auto request = [&](const std::optional<int64_t>& last) {
        --budget.requests;
        const nlohmann::json raw = fetch(interval.base, last ? interval.page_until(*last) : std::string());
        TossPage page{parse_candles(raw, interval.base), json_str(raw, "nextBefore").empty()};
        // A later bar would be stored outside the stretch this page vouches for.
        while (last && !page.bars.empty() && page.bars.back().time > *last) page.bars.pop_back();
        return page;
    };
    // False when the page contradicts what is stored, or may do so.
    const auto remember = [&](const TossPage& page, const std::optional<int64_t>& last) {
        if (!use_cache) return true;
        const auto changing = std::upper_bound(page.bars.begin(), page.bars.end(), newest_final,
                                               [](int64_t time, const Candle& c) { return time < c.time; });
        if (changing == page.bars.begin()) return true;
        const std::vector<Candle> settled(page.bars.begin(), changing);
        const int64_t known_until = last && *last <= newest_final ? *last : settled.back().time;
        const auto result = cache_.store(series, settled, known_until + interval.step, page.first, revision, now_ms);
        if (result == CandleCache::StoreResult::Failed) use_cache = false;
        return result == CandleCache::StoreResult::Done;
    };

    while (more && got.whole() < query.count) {
        try {
            if (use_cache && end) {
                const auto rows = (query.count - got.whole() + 1) * static_cast<std::size_t>(interval.bucket / interval.step);
                const auto cached = cache_.read(series, *end, rows, checked_since, revision);
                if (cached && cached->outdated) return std::nullopt;
                if (cached && !cached->bars.empty()) {
                    const int64_t oldest = cached->bars.back().time;
                    if (cached->recheck) {
                        const TossPage page = request(cached->recheck);
                        if (!page.bars.empty() && page.bars.back().time == *cached->recheck) {
                            if (!remember(page, cached->recheck)) return std::nullopt;
                            checked_since = 0;
                        } else {
                            // Toss no longer has the oldest bars, so nothing can vouch for them. Try with those that
                            // are needed now; when they are gone as well, let Toss say what there is.
                            cache_.drop_before(series, *cached->recheck < oldest ? oldest : *end);
                        }
                        continue;
                    }
                    for (const Candle& c : cached->bars) got.add(c);
                    end = oldest;
                    continue;
                }
                if (cached && cached->first) {
                    more = false;
                    break;
                }
            }
            if (got.whole() > 0 && budget.spent()) break;
            const TossPage page = request(end);
            if (!remember(page, end)) return std::nullopt;
            bool older = false;
            for (auto it = page.bars.rbegin(); it != page.bars.rend(); ++it) {
                if (end && it->time >= *end) continue;
                got.add(*it);
                older = true;
            }
            if (older) end = got.oldest();
            more = older && !page.first;
        } catch (const ApiError& e) {
            if (got.whole() == 0) throw;
            log_warn("candles of " + query.symbol + ": returning a shorter page after " + e.code());
            break;
        }
    }

    CandlePage out;
    out.more = more;
    out.candles = got.merge(query.count, out.more);
    out.revision = revision;
    return out;
}

}  // namespace tqtr
